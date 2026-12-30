using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using Row = System.Collections.Generic.IDictionary<string,object>;

namespace NexusSetup
{
    // The only outgoing representation. Build again after any edits, before
    // opening a public draft or saving an offline proposal.
    internal sealed class NnmCompatibilityReport
    {
        internal const int Limit = 256 * 1024;
        const string Issue = "https://github.com/williamstosh/NR-Nexus-Database/issues/new";
        static readonly Regex PrivateKey = new Regex(
            @"(?:token|secret|password|authorization|username|computername|hostname|serialnumber|machineid|steamid|accountid|deviceid|userid|email|filepath|ipaddress|macaddress|luid|uuid|apikey|sessionid)$",
            RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
        static readonly Regex PrivateText = new Regex(
            @"(?:\\|\b[a-z]:/|(?:^|[\s:=])/[^/ ]+/|://|%[a-z_]+%)[^\r\n]*|" +
            @"\b(?:Bearer\s+\S+|AKIA[A-Z0-9]{16}|7656119\d{10}|S-1-5-\d+[\d-]*|GPU-[\da-f-]{8,})|" +
            @"\b(?:[a-f0-9]{2}[:-]){5}[a-f0-9]{2}\b|\b[a-f0-9]{8}(?:-[a-f0-9]{4}){3}-[a-f0-9]{12}\b|" +
            @"\b(?:user_?name|machine_?id|serial_?number|(?:steam|account|device|user)_?id)\s*[:=]\s*\S+",
            RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
        internal readonly string Json, Preview, GameId;
        internal readonly byte[] Bytes;

        internal static Row New(string gameId, string installedVersion, string api, string route)
        {
            var results = new Dictionary<string,object>();
            foreach (string feature in NnmDatabase.Features)
                results[feature] = new { status = "unknown", motion = (string)null, depth = (string)null };
            var empty = new Dictionary<string,object>();
            var report = new {
                report_id = "nnm-" + Guid.NewGuid().ToString("N"), game_id = gameId,
                date = DateTime.UtcNow.ToString("yyyy-MM-dd", CultureInfo.InvariantCulture),
                game_build = (string)null, nexus_build = String.IsNullOrWhiteSpace(installedVersion) ? null : installedVersion,
                hardware = new { gpu = (string)null, driver = (string)null }, api, route, settings = empty,
                resolution = new { render = (int[])null, output = (int[])null }, hdr = (string)null,
                results, metrics = empty, evidence_ids = new string[0], source = "community", notes = (string)null
            };
            var initial = new { schema_version = 1, report, rules = new object[0] };
            return NnmDatabase.ParseObject(NnmDatabase.Utf8.GetBytes(NnmDatabase.Serializer().Serialize(initial)), Limit);
        }

        static string Redact(string value, string key = null)
        {
            string text = NnmFeedback.Redact(value);
            text = Regex.Replace(text, @"[\x00-\x1f\x7f-\x9f\u202a-\u202e\u2066-\u2069]+", " ");
            string host = Environment.MachineName;
            if (!String.IsNullOrEmpty(host))
                text = Regex.Replace(text, @"(?<!\w)" + Regex.Escape(host) + @"(?!\w)", "<host>", RegexOptions.IgnoreCase);
            if (key != "game_build" && key != "nexus_build" && key != "driver")
                text = Regex.Replace(text, @"\b(?:\d{1,3}\.){3}\d{1,3}\b", "<redacted>");
            return PrivateText.Replace(text, "<redacted>");
        }

        static object Scrub(object value, string property = null)
        {
            var row = value as Row;
            var items = value as object[];
            if (row != null) {
                foreach (string key in row.Keys.ToArray()) {
                    string normalized = Regex.Replace(key, "[^A-Za-z0-9]", "");
                    if (key.Contains("/") || PrivateKey.IsMatch(normalized) || Redact(key) != key) row.Remove(key);
                    else row[key] = Scrub(row[key], key);
                }
            } else if (items != null) {
                for (int i = 0; i < items.Length; ++i) items[i] = Scrub(items[i]);
            } else if (value is string) {
                NnmDatabase.Require(((string)value).Length <= 2048);
                return Redact((string)value, property);
            }
            return value;
        }

        static byte[] Encode(Row value)
        {
            // Preserve floating-point measurements (e.g. 60.0) on re-export so
            // an otherwise identical report retains its canonical identity.
            byte[] bytes = NnmDatabase.Utf8.GetBytes(NnmDatabase.Canonical(value));
            NnmDatabase.Require(bytes.Length <= Limit);
            return bytes;
        }

        internal static Row Parse(byte[] bytes, string expectedGame)
        {
            var root = NnmDatabase.ParseObject(bytes, Limit);
            NnmDatabase.Require(root.Count == 3);
            Scrub(root);
            var report = root.Obj("report");
            NnmDatabase.Require(report != null && (expectedGame == null || expectedGame == report.Str("game_id")));
            report["source"] = "community";
            report["evidence_ids"] = new object[0];
            NnmDatabase.CheckReport(report);
            var rules = NnmDatabase.ArrayOf(root, "rules");
            NnmDatabase.Require(rules.Length <= 64);
            var seen = new HashSet<string>(StringComparer.Ordinal);
            foreach (object item in rules) {
                var rule = item as Row;
                NnmDatabase.Require(rule != null && seen.Add(rule.Str("rule_id")));
                if (!NnmDatabase.IsBridgeSource(rule, report)) {
                    foreach (string key in new[] { "game_id", "game_build", "api", "route" })
                        NnmDatabase.Require(rule.ContainsKey(key) && Object.Equals(rule[key], report[key]));
                }
                rule["revision"] = 1;
                rule["history"] = rule["sources"] = new object[0];
                foreach (var field in rule.Rows("fields")) {
                    field["confidence"] = new Dictionary<string,object> {
                        { "source", "community" }, { "state", "learning" }, { "score", 0 },
                        { "verified_sessions", 0 }, { "last_verified_at", null }, { "contradictions", 0 },
                        { "layout", rule.Str("layout") }, { "evidence_ids", new object[] { report["report_id"] } }
                    };
                }
                NnmDatabase.CheckRule(rule);
            }
            return root;
        }

        internal NnmCompatibilityReport(Row packet, bool includeRules, bool includeHardware)
        {
            var clean = Parse(Encode(new Dictionary<string,object> {
                { "schema_version", 1 }, { "report", packet.Obj("report") },
                { "rules", includeRules ? NnmDatabase.ArrayOf(packet, "rules") : new object[0] }
            }), null);
            if (!includeHardware) {
                var hardware = clean.Obj("report").Obj("hardware");
                hardware["gpu"] = hardware["driver"] = null;
            }
            GameId = clean.Obj("report").Str("game_id");
            Bytes = Encode(clean);
            Json = NnmDatabase.Utf8.GetString(Bytes);
            var indented = NnmDatabase.Canonical(clean, 0);
            Preview = NnmDatabase.Utf8.GetByteCount(indented) <= Limit ? indented : Json;
        }

        internal void Save(string path)
        {
            NnmDatabase.Require(String.Equals(Path.GetExtension(path), ".json", StringComparison.OrdinalIgnoreCase) &&
                !String.Equals(Path.GetFileName(path), "scene-feed.json", StringComparison.OrdinalIgnoreCase));
            NnmDatabaseCache.AtomicWrite(path, Bytes);
        }

        // Uri.EscapeDataString has a Framework-specific length limit. Long
        // proposals are pasted by the player after an explicit clipboard prompt.
        internal string Draft(out string copy)
        {
            string url = Issue + "?title=" + Uri.EscapeDataString("[Compatibility] " + GameId);
            string body = "```json\n" + Json + "\n```";
            copy = null;
            if (body.Length <= 2000) {
                string full = url + "&body=" + Uri.EscapeDataString(body);
                if (full.Length <= 2000) return full;
            }
            copy = body;
            return url;
        }
    }
}
