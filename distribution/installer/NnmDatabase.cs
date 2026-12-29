using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.Serialization.Json;
using System.Text;
using System.Text.RegularExpressions;
using System.Web.Script.Serialization;
using System.Xml;
using Row = System.Collections.Generic.IDictionary<string,object>;

namespace NexusSetup
{
    // This reader never executes a rule or changes the detected renderer. It also
    // validates fields used only by Nexus before replacing their shared snapshot.
    internal sealed class NnmDatabase
    {
        internal const int MaxBytes = 16 * 1024 * 1024;
        internal static readonly UTF8Encoding Utf8 = new UTF8Encoding(false, true);
        internal static readonly string[] Features = { "nr", "sr", "fg" };
        internal static readonly string[] Statuses = { "unknown", "passed", "partial", "failed", "off" };
        internal static readonly string[] Apis = { "dx9", "dx9ex", "dx10", "dx11", "dx12", "vulkan", "opengl" };
        internal static readonly string[] Routes = { "native", "bridge", "carrier" };
        internal static readonly string[] LicenseNames = { "LICENSE", "THIRD_PARTY_NOTICES.md", "sources/luma-license.md" };
        static readonly string[] Fields = { "motion", "depth", "camera", "jitter", "reset", "history", "hudless", "ui", "layers", "dimensions", "pass", "sr", "color" };
        readonly Dictionary<string,Row> games, reports, rules;
        readonly Dictionary<string,long> revoked = new Dictionary<string,long>();
        readonly Row document;
        internal readonly long Version;
        internal readonly string Digest;
        internal Row Notices { get { return document.Obj("notices"); } }

        internal static void Require(bool valid)
        {
            if (!valid) throw new InvalidDataException("Invalid Scene Feed data.");
        }

        internal static JavaScriptSerializer Serializer()
        {
            return new JavaScriptSerializer { MaxJsonLength = MaxBytes, RecursionLimit = 32 };
        }

        // JavaScriptSerializer silently discards duplicate property names. Use
        // the Framework JSON reader so conflicting IDs and revisions fail closed.
        static object ReadValue(XmlDictionaryReader reader)
        {
            string type = reader.GetAttribute("type");
            Require(reader.GetAttribute("__type") == null);
            if (type == "object" || type == "array") {
                bool empty = reader.IsEmptyElement;
                reader.ReadStartElement();
                var row = type == "object" ? new Dictionary<string,object>() : null;
                var values = type == "array" ? new List<object>() : null;
                if (!empty) {
                    while (reader.NodeType == XmlNodeType.Element) {
                        if (row == null) values.Add(ReadValue(reader));
                        else {
                            string name = reader.GetAttribute("item") ?? reader.LocalName;
                            Require((Regex.IsMatch(name, @"\A[A-Za-z0-9._-]{1,96}\z") ||
                                name == "sources/luma-license.md") && !row.ContainsKey(name));
                            row.Add(name, ReadValue(reader));
                        }
                    }
                    reader.ReadEndElement();
                }
                return row == null ? (object)values.ToArray() : row;
            }
            string value = reader.ReadElementContentAsString();
            if (type == "string") return value;
            if (type == "null") return null;
            if (type == "boolean") return Boolean.Parse(value);
            Require(type == "number" && Regex.IsMatch(value, @"\A-?(?:0|[1-9][0-9]*)(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?\z"));
            long n;
            if (Int64.TryParse(value, NumberStyles.Integer, CultureInfo.InvariantCulture, out n)) {
                if (n >= Int32.MinValue && n <= Int32.MaxValue) return (int)n;
                return n;
            }
            double x = Double.Parse(value, NumberStyles.Float, CultureInfo.InvariantCulture);
            Require(Numeric(x));
            return x;
        }

        internal static Row ParseObject(byte[] bytes, int limit, bool protectFuture = false)
        {
            Require(bytes.Length > 0 && bytes.Length <= limit);
            Utf8.GetCharCount(bytes);
            var quotas = new XmlDictionaryReaderQuotas { MaxDepth = 22, MaxStringContentLength = limit, MaxArrayLength = limit };
            using (var reader = JsonReaderWriterFactory.CreateJsonReader(bytes, 0, bytes.Length, Utf8, quotas, null)) {
                reader.MoveToContent();
                var json = ReadValue(reader) as Row;
                Require(json != null && reader.EOF);
                long schema = Number(json, "schema_version");
                if (protectFuture && schema > 1) throw new NotSupportedException("Newer Scene Feed schema.");
                Require(schema == 1);
                return json;
            }
        }

        internal static object[] ArrayOf(Row parent, string key)
        {
            object value;
            if (parent == null || !parent.TryGetValue(key, out value) || !(value is object[]))
                throw new InvalidDataException("Expected a Scene Feed array.");
            return (object[])value;
        }

        internal static bool IsId(string id)
        {
            return id != null && id.Length <= 160 && !id.EndsWith(".", StringComparison.Ordinal) &&
                Regex.IsMatch(id, @"\A[a-z0-9][a-z0-9._-]*\z") &&
                !Regex.IsMatch(id, @"\A(?:con|prn|aux|nul|com[1-9]|lpt[1-9])(?:\.|\z)");
        }

        static bool HasId(Row row, string key)
        {
            return row != null && row.ContainsKey(key) && IsId(row[key] as string);
        }

        static long Number(Row row, string key, long min = 1, long max = UInt32.MaxValue)
        {
            object value;
            if (!row.TryGetValue(key, out value) || !(value is int || value is long))
                throw new InvalidDataException("Expected a Scene Feed integer.");
            long n = Convert.ToInt64(value);
            Require(n >= min && n <= max);
            return n;
        }

        static void Shape(Row row, string required, string optional = "")
        {
            var keys = required.Split(' ');
            Require(row != null && keys.All(row.ContainsKey) &&
                row.Keys.All(k => keys.Contains(k) || (optional.Length != 0 && optional.Split(' ').Contains(k))));
        }

        static bool Text(object value, int max = 160)
        {
            var s = value as string;
            return !String.IsNullOrEmpty(s) && s.Length <= max;
        }

        static void Translation(Row row)
        {
            Shape(row, "en zh");
            Require(Text(row["en"], 2048) && Text(row["zh"], 2048));
        }

        static void Ids(Row row, string key)
        {
            var ids = ArrayOf(row, key);
            Require(ids.All(x => IsId(x as string)) && ids.Distinct().Count() == ids.Length);
        }

        static bool Numeric(object value)
        {
            return value is decimal || value is int || value is long ||
                (value is double && !Double.IsInfinity((double)value) && !Double.IsNaN((double)value));
        }

        static Dictionary<string,Row> Index(Row root, string key, string id)
        {
            var index = new Dictionary<string,Row>(StringComparer.Ordinal);
            foreach (object item in ArrayOf(root, key)) {
                var row = item as Row;
                Require(HasId(row, id));
                index.Add(row.Str(id), row);
            }
            return index;
        }

        internal static bool Same(object a, object b)
        {
            var left = a as Row;
            var right = b as Row;
            if (left != null) return right != null && left.Count == right.Count &&
                left.All(p => right.ContainsKey(p.Key) && Same(p.Value, right[p.Key]));
            var xs = a as object[];
            var ys = b as object[];
            if (xs != null) return ys != null && xs.Length == ys.Length && xs.Zip(ys, Same).All(equal => equal);
            return Object.Equals(a, b);
        }

        internal static void CheckReport(Row report)
        {
            Shape(report, "report_id game_id date game_build nexus_build hardware api route settings resolution hdr results metrics evidence_ids source", "notes");
            Require(HasId(report, "report_id") && HasId(report, "game_id"));
            DateTime date;
            Require(DateTime.TryParseExact(report.Str("date"), "yyyy-MM-dd", CultureInfo.InvariantCulture, DateTimeStyles.None, out date));
            Require(new[] { "nexus", "community", "upstream" }.Contains(report.Str("source")));
            Require(report.ContainsKey("api") && (report["api"] == null || Apis.Contains(report.Str("api"))));
            Require(report.ContainsKey("route") && (report["route"] == null || Routes.Contains(report.Str("route"))));
            Require(report.Obj("hardware") != null && report.Obj("settings") != null && report.Obj("metrics") != null);
            Shape(report.Obj("hardware"), "gpu driver");
            Require(report.Obj("hardware").Values.All(x => x == null || Text(x)));
            foreach (string key in new[] { "game_build", "nexus_build", "hdr" })
                Require(report[key] == null || Text(report[key]));
            Require(report.Obj("metrics").Values.All(x => x == null || (Numeric(x) && Convert.ToDouble(x) >= 0)));
            Require(report.Obj("settings").Values.All(x => x == null || x is bool || Numeric(x) ||
                (x is string && ((string)x).Length <= 256)));
            if (report.ContainsKey("notes") && report["notes"] != null && !Text(report["notes"], 2048))
                Translation(report.Obj("notes"));
            var resolution = report.Obj("resolution");
            Shape(resolution, "render output");
            foreach (string key in new[] { "render", "output" }) {
                if (resolution[key] == null) continue;
                var size = ArrayOf(resolution, key);
                Require(size.Length == 2 && size.All(x => (x is int || x is long) &&
                    Convert.ToInt64(x) > 0 && Convert.ToInt64(x) <= UInt32.MaxValue));
            }
            Shape(report.Obj("results"), "nr sr fg");
            foreach (string key in Features) {
                var result = report.Obj("results").Obj(key);
                Shape(result, "status motion depth", "algorithm path");
                Require(Statuses.Contains(result.Str("status")) && result.Values.All(x => x == null || Text(x)));
            }
            Ids(report, "evidence_ids");
        }

        // The link alone does not verify the source reader. A Carrier can
        // describe a Bridge capture only within the same game, build and API.
        internal static bool IsBridgeSource(Row rule, Row report)
        {
            return rule.Str("route") == "bridge" && report.Str("route") == "carrier" &&
                report.Str("game_id").Length != 0 && report.Str("api").Length != 0 &&
                new[] { "game_id", "game_build", "api" }.All(key =>
                    rule.ContainsKey(key) && Object.Equals(rule[key], report[key]));
        }

        bool CatalogBridgeSource(Row rule, Row report)
        {
            if (IsBridgeSource(rule, report)) return true;
            // Only the catalog can link a game-specific source calibration
            // to a shared reader through the game's known engine version.
            if (rule["game_id"] != null || rule["game_build"] != null || rule.Str("route") != "bridge" ||
                report.Str("route") != "carrier" || report.Str("source") != "community" ||
                rule.Str("api") != report.Str("api")) return false;
            var game = games[report.Str("game_id")];
            var version = game["engine_version"] as string;
            var match = rule.Obj("match");
            return (!match.ContainsKey("scope") || match.Str("scope") == "engine") &&
                (!match.ContainsKey("tested_build") || match["tested_build"] == null) &&
                String.Equals(rule.Str("engine"), game.Str("engine"), StringComparison.OrdinalIgnoreCase) &&
                !String.IsNullOrWhiteSpace(version) && version != "*" &&
                !String.Equals(version, "unknown", StringComparison.OrdinalIgnoreCase) &&
                match.ContainsKey("engine_version") && Object.Equals(match["engine_version"], version);
        }

        static bool CalibrationDigest(string id)
        {
            return Regex.IsMatch(id, @"\Averified-calibration-[0-9a-f]{64}\z");
        }

        bool MeasuredBy(Row rule, Row report, bool reviewed)
        {
            // Only an offline review can attribute the source calibration
            // carried by a community report. Carrier consumption is separate.
            bool calibrated = reviewed && report.Str("source") == "community";
            if (calibrated && CatalogBridgeSource(rule, report)) return true;
            return (calibrated || report.Str("source") == "nexus") &&
                report.Str("api") == rule.Str("api") && report.Str("route") == rule.Str("route") &&
                (rule["game_build"] == null || rule.Str("game_build") == report.Str("game_build"));
        }

        internal static void CheckRule(Row rule)
        {
            Shape(rule, "rule_id revision game_id engine game_build api route layout match fields settings sources history");
            Require(HasId(rule, "rule_id") && rule.ContainsKey("game_id") &&
                (rule["game_id"] == null || HasId(rule, "game_id")));
            Number(rule, "revision");
            Require(Apis.Contains(rule.Str("api")) && Routes.Contains(rule.Str("route")) &&
                !String.IsNullOrWhiteSpace(rule.Str("engine")) && rule.Obj("match") != null);
            Require(Text(rule["engine"]) && (rule["game_build"] == null || Text(rule["game_build"])));
            Require(rule["layout"] is string && rule.Str("layout") != "0000000000000000" && Regex.IsMatch(rule.Str("layout"), @"\A[0-9a-f]{16}\z"));
            var fields = Index(rule, "fields", "field");
            Require(fields.Count != 0);
            var match = rule.Obj("match");
            if (match.ContainsKey("calibrations")) {
                foreach (object item in ArrayOf(match, "calibrations")) {
                    var calibration = item as Row;
                    Shape(calibration, "event_id digest field outcome");
                    Require(Regex.IsMatch(calibration.Str("event_id"), @"\A[0-9a-f]{32}\z") &&
                        Regex.IsMatch(calibration.Str("digest"), @"\A[0-9a-f]{64}\z") &&
                        fields.ContainsKey(calibration.Str("field")) &&
                        (calibration.Str("outcome") == "proof" || calibration.Str("outcome") == "conflict"));
                }
            }
            foreach (var field in fields.Values) {
                Shape(field, "field method format value words confidence");
                Require(Fields.Contains(field.Str("field")) && Regex.IsMatch(field.Str("method"), @"\A[a-z0-9._-]{1,47}\z"));
                Require(field["value"] is string && Regex.IsMatch(field.Str("value"), @"\A[ -~]{0,159}\z"));
                Number(field, "format", 0, UInt32.MaxValue);
                var words = ArrayOf(field, "words");
                Require(words.Length <= 16 && words.All(v => (v is int || v is long) &&
                    Convert.ToInt64(v) >= 0 && Convert.ToInt64(v) <= UInt32.MaxValue));
                var confidence = field.Obj("confidence");
                Shape(confidence, "score state source evidence_ids verified_sessions layout last_verified_at contradictions");
                Require(confidence.Str("layout") == rule.Str("layout"));
                long score = Number(confidence, "score", 0, 100);
                long sessions = Number(confidence, "verified_sessions", 0);
                long contradictions = Number(confidence, "contradictions", 0);
                string source = confidence.Str("source");
                Require(new[] { "nexus", "engine", "mod", "upstream", "local", "hint", "community" }.Contains(source));
                Require(source != "community" || (score < 95 && sessions == 0));
                DateTime date;
                Require(confidence["last_verified_at"] == null ||
                    DateTime.TryParseExact(confidence.Str("last_verified_at"), "yyyy-MM-dd", CultureInfo.InvariantCulture, DateTimeStyles.None, out date));
                Require(confidence.Str("state") == "learning" || (confidence.Str("state") == "confirmed" && score >= 95 &&
                    source != "hint" && source != "local" && contradictions == 0 && confidence["last_verified_at"] != null));
                Ids(confidence, "evidence_ids");
            }
            Ids(rule, "settings");
            foreach (object item in ArrayOf(rule, "sources")) {
                var source = item as Row;
                Shape(source, "project commit path license extractor version");
                Number(source, "version");
                Require(Regex.IsMatch(source.Str("commit"), @"\A[0-9a-f]{40}\z") &&
                    Text(source["project"]) && Text(source["license"]) && Text(source["extractor"]) &&
                    Text(source["path"], 2048) && source.Str("path").IndexOfAny(new[] { ':', '\\' }) < 0 &&
                    !source.Str("path").Split('/').Any(p => p == "" || p == "." || p == ".."));
            }
            long revision = 1;
            foreach (object item in ArrayOf(rule, "history")) {
                var change = item as Row;
                Shape(change, "revision reason", "commit digest");
                Require(Number(change, "revision") == revision++ && Text(change["reason"], 2048));
            }
            Require(revision == Number(rule, "revision"));
        }

        internal NnmDatabase(byte[] bytes, bool protectFuture = false)
        {
            document = ParseObject(bytes, MaxBytes, protectFuture);
            Shape(document, "schema_version data_version games reports rules revocations", "notices");
            if (document.ContainsKey("notices")) {
                Require(Notices != null && Notices.Count == LicenseNames.Length);
                foreach (string name in LicenseNames)
                    Require(Notices.ContainsKey(name) && Notices[name] is string &&
                        !String.IsNullOrWhiteSpace((string)Notices[name]) && Utf8.GetByteCount((string)Notices[name]) <= 262144 &&
                        !Regex.IsMatch((string)Notices[name], @"[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]"));
            }
            Version = Number(document, "data_version");
            games = Index(document, "games", "game_id");
            reports = Index(document, "reports", "report_id");
            rules = Index(document, "rules", "rule_id");
            foreach (object item in ArrayOf(document, "revocations")) {
                var row = item as Row;
                Shape(row, "rule_id revision reason");
                Require(HasId(row, "rule_id") && Text(row["reason"], 2048));
                string id = row.Str("rule_id");
                Require(Number(row, "revision") > Revoked(id));
                revoked[id] = Number(row, "revision");
            }
            foreach (var game in games.Values) {
                Shape(game, "game_id name app_id platforms executables engine engine_version apis routes settings rule_ids");
                Translation(game.Obj("name"));
                Require(game["app_id"] == null || (game["app_id"] is string && Regex.IsMatch(game.Str("app_id"), @"\A[0-9]{1,20}\z")));
                Require(ArrayOf(game, "executables").All(x => x is string &&
                    Path.GetFileName((string)x) == (string)x && ((string)x).EndsWith(".exe", StringComparison.OrdinalIgnoreCase)));
                Require(ArrayOf(game, "apis").All(x => Apis.Contains(x as string)));
                Require(ArrayOf(game, "routes").All(x => Routes.Contains(x as string)));
                Ids(game, "platforms");
                Ids(game, "rule_ids");
                foreach (string id in ArrayOf(game, "rule_ids")) {
                    Row rule;
                    Require(rules.TryGetValue(id, out rule) && rule.ContainsKey("game_id"));
                    // Only a shared shader layout can cross engine boundaries.
                    // A reference never establishes game identity or a test result.
                    Require(rule["game_id"] != null ? rule.Str("game_id") == game.Str("game_id") :
                        rule.Str("engine") == game.Str("engine") || rule.Obj("match").Str("scope") == "shader");
                }
                foreach (var setting in Index(game, "settings", "id").Values) {
                    Shape(setting, "id fields en zh evidence_ids");
                    Require(Text(setting["en"], 2048) && Text(setting["zh"], 2048) &&
                        ArrayOf(setting, "fields").All(f => Fields.Contains(f as string)));
                    Ids(setting, "evidence_ids");
                }
            }
            foreach (var report in reports.Values) {
                CheckReport(report);
                Require(games.ContainsKey(report.Str("game_id")));
            }
            foreach (var rule in rules.Values) {
                CheckRule(rule);
                if (rule["game_id"] != null) {
                    Row game;
                    Require(games.TryGetValue(rule.Str("game_id"), out game));
                    Require(ArrayOf(game, "rule_ids").Contains(rule["rule_id"]) &&
                        (game["engine"] == null || game.Str("engine") == rule.Str("engine")));
                    Require(ArrayOf(rule, "settings").All(id => game.Rows("settings").Any(s => s.Str("id") == (string)id)));
                }
                foreach (var field in rule.Rows("fields")) {
                    var confidence = field.Obj("confidence");
                    var ids = ArrayOf(confidence, "evidence_ids").Cast<string>();
                    var evidence = ids.Where(reports.ContainsKey).Select(id => reports[id]).ToList();
                    if (confidence.Str("state") == "confirmed") {
                        bool reviewed = confidence.Str("source") == "nexus" &&
                            ids.Any(id => !reports.ContainsKey(id) && CalibrationDigest(id));
                        bool measured = Number(confidence, "verified_sessions", 0) > 0 &&
                            evidence.Any(r => MeasuredBy(rule, r, reviewed));
                        bool equivalent = new[] { "mod", "upstream", "engine" }.Contains(confidence.Str("source")) &&
                            rule.Rows("sources").Any() && ids.Any(id => reports.ContainsKey(id)
                                ? reports[id].Str("source") != "community" : !CalibrationDigest(id));
                        Require(measured || equivalent);
                    }
                    foreach (var report in evidence) {
                        if (CatalogBridgeSource(rule, report)) continue;
                        foreach (string key in new[] { "game_id", "game_build", "api", "route" })
                            Require(rule[key] == null || report[key] == null || rule.Str(key) == report.Str(key));
                    }
                }
                Require(Number(rule, "revision") > Revoked(rule.Str("rule_id")));
            }
            using (var stream = new MemoryStream(bytes)) Digest = NnmAssets.Hash(stream).ToLowerInvariant();
        }

        long Revoked(string id)
        {
            long revision;
            return revoked.TryGetValue(id, out revision) ? revision : 0;
        }

        // Revision digests use sorted, compact, unescaped UTF-8 with one LF.
        internal static string Canonical(object value, int indent = -1)
        {
            var row = value as Row;
            var array = value as object[];
            if (row != null || array != null) {
                string start = row != null ? "{" : "[";
                string end = row != null ? "}" : "]";
                if (row != null ? row.Count == 0 : array.Length == 0) return start + end;
                int next = indent < 0 ? -1 : indent + 2;
                string line = indent < 0 ? "" : "\r\n" + new string(' ', next);
                var values = row == null ? array.Select(v => Canonical(v, next)) :
                    row.Keys.OrderBy(k => k, StringComparer.Ordinal).Select(k =>
                        Canonical(k) + (indent < 0 ? ":" : ": ") + Canonical(row[k], next));
                return start + line + String.Join("," + line, values) +
                    (indent < 0 ? "" : "\r\n" + new string(' ', indent)) + end;
            }
            if (value is string) {
                var escaped = ((string)value).Replace("\\", "\\\\").Replace("\"", "\\\"");
                return "\"" + Regex.Replace(escaped, @"[\x00-\x1f]", m => "\\u" + ((int)m.Value[0]).ToString("x4")) + "\"";
            }
            if (value == null) return "null";
            if (value is bool) return (bool)value ? "true" : "false";
            if (value is double) {
                string real = ((double)value).ToString("R", CultureInfo.InvariantCulture).ToLowerInvariant();
                return real.Contains(".") || real.Contains("e") ? real : real + ".0";
            }
            Require(Numeric(value));
            return Convert.ToString(value, CultureInfo.InvariantCulture);
        }

        // Equal versions must describe exactly the same data. A previously
        // issued rule may disappear only behind an explicit revocation.
        internal bool Covers(NnmDatabase previous)
        {
            if (previous == null || Object.ReferenceEquals(previous, this)) return true;
            if (Version == previous.Version) return Digest == previous.Digest || Same(document, previous.document);
            if (previous.Notices != null && Notices == null) return false;
            if (Version < previous.Version || previous.revoked.Any(r => Revoked(r.Key) < r.Value)) return false;
            var ledger = document.Rows("revocations").ToDictionary(r => Tuple.Create(r.Str("rule_id"), Number(r, "revision")));
            foreach (var row in previous.document.Rows("revocations")) {
                Row current;
                if (!ledger.TryGetValue(Tuple.Create(row.Str("rule_id"), Number(row, "revision")), out current) || !Same(row, current))
                    return false;
            }
            foreach (var pair in previous.reports)
                if (!reports.ContainsKey(pair.Key) || !Same(pair.Value, reports[pair.Key])) return false;
            foreach (var pair in previous.rules) {
                long before = Number(pair.Value, "revision");
                Row current;
                if (!rules.TryGetValue(pair.Key, out current)) {
                    if (Revoked(pair.Key) < before) return false;
                } else {
                    long after = Number(current, "revision");
                    if (after < before || (after == before && !Same(pair.Value, current))) return false;
                    var oldHistory = ArrayOf(pair.Value, "history");
                    if (!Same(oldHistory, ArrayOf(current, "history").Take(oldHistory.Length).ToArray())) return false;
                    if (after > before) {
                        var change = (Row)ArrayOf(current, "history")[oldHistory.Length];
                        if (change.ContainsKey("digest") && change.Str("digest") !=
                            NnmAssets.HashText(Canonical(pair.Value) + "\n").ToLowerInvariant()) return false;
                    }
                }
            }
            return true;
        }

        internal static string SteamId(GameEntry game)
        {
            uint id;
            return game != null && game.Store == "Steam" &&
                UInt32.TryParse(game.Id, NumberStyles.None, CultureInfo.InvariantCulture, out id) && id > 0
                ? id.ToString(CultureInfo.InvariantCulture) : null;
        }

        internal Row Match(GameEntry game, string exe)
        {
            string app = SteamId(game);
            string name = String.IsNullOrEmpty(exe) ? null : Path.GetFileName(exe);
            bool knownApp = app != null && games.Values.Any(g => g.Str("app_id") == app);
            var candidates = games.Values.Where(g => {
                var files = ArrayOf(g, "executables");
                bool byName = name != null && files.Any(x => String.Equals((string)x, name, StringComparison.OrdinalIgnoreCase));
                if (knownApp || (app != null && g["app_id"] != null))
                    return app == g.Str("app_id") && (name == null || files.Length == 0 || byName);
                return byName;
            }).Take(2).ToList();
            return candidates.Count == 1 ? candidates[0] : null;
        }

        // Read-only catalog identity candidates for exact legacy Learn keys.
        internal IEnumerable<Row> HistoryProfiles() { return games.Values; }

        internal IEnumerable<Row> Reports(string gameId)
        {
            return reports.Values.Where(r => r.Str("game_id") == gameId)
                .OrderByDescending(r => r.Str("date"), StringComparer.Ordinal)
                .ThenBy(r => r.Str("report_id"), StringComparer.Ordinal);
        }
    }
}
