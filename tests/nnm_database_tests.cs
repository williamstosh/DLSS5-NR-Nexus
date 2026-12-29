using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using Row = System.Collections.Generic.IDictionary<string,object>;

namespace NexusSetup
{
    internal static class NnmDatabaseTests
    {
        static int count;
        static void Check(bool ok, string name)
        {
            if (!ok) throw new InvalidOperationException(name);
            Console.WriteLine("PASS " + name);
            count++;
        }

        static void Reject(Action action, string name)
        {
            try { action(); }
            catch (InvalidDataException) { Check(true, name); return; }
            catch (System.Xml.XmlException) { Check(true, name); return; }
            throw new InvalidOperationException("Unexpectedly accepted " + name);
        }

        static byte[] Bytes(object value)
        {
            return NnmDatabase.Utf8.GetBytes(NnmDatabase.Serializer().Serialize(value));
        }

        static Row ObjectOf(object value)
        {
            return NnmDatabase.ParseObject(Bytes(value), NnmDatabase.MaxBytes);
        }

        static Row Fixture()
        {
            var packet = NnmCompatibilityReport.New("fixture", "2.4.0", "dx11", "native");
            var report = packet.Obj("report");
            report["report_id"] = "test";
            report["source"] = "nexus";
            var game = new {
                game_id = "fixture", name = new { en = "Fixture", zh = "样例" }, app_id = "42",
                platforms = new[] { "steam" }, executables = new[] { "Test.exe" }, engine = "Unity",
                engine_version = (string)null, apis = new[] { "dx11" }, routes = new[] { "native" },
                settings = new[] { new { id = "aa", fields = new[] { "motion" }, en = "Use TAA", zh = "开启 TAA", evidence_ids = new[] { "test" } } },
                rule_ids = new[] { "motion" }
            };
            var rule = new {
                rule_id = "motion", revision = 1, game_id = "fixture", engine = "Unity", game_build = (string)null,
                api = "dx11", route = "native", layout = "123456789abcdef0", match = new { note = "合成", scale = 0.5 },
                fields = new[] { new { field = "motion", method = "motion.decode", format = 34, value = "plain/uv/x-/y-",
                    words = new int[0], confidence = new { score = 98, state = "confirmed", source = "nexus",
                        evidence_ids = new[] { "test" }, verified_sessions = 2, layout = "123456789abcdef0",
                        last_verified_at = "2026-12-29", contradictions = 0 } } },
                settings = new[] { "aa" }, sources = new object[0], history = new object[0]
            };
            return ObjectOf(new { schema_version = 1, data_version = 1, games = new[] { game }, reports = new[] { report },
                rules = new[] { rule }, revocations = new object[0] });
        }

        static void Snapshot(string root)
        {
            var first = Fixture();
            var db = new NnmDatabase(Bytes(first));
            var updated = Fixture();
            updated["data_version"] = 2;
            var rule = updated.Rows("rules").Single();
            rule["revision"] = 2;
            // Canonical UTF-8 + LF, computed independently by the data builder.
            rule["history"] = new[] { new { revision = 1, reason = "test",
                digest = "769a39a5cd659a52c5d0b5ddc39bdc40a2b0e194c402d7893250d0dd3a21d8e4" } };
            Check(new NnmDatabase(Bytes(updated)).Covers(db), "Unicode and fractional revision digest");
            rule["history"] = new[] { new { revision = 1, reason = "test", digest = new string('a', 64) } };
            Check(!new NnmDatabase(Bytes(updated)).Covers(db), "reject divergent revision digest");
            var licensed = Fixture();
            licensed["notices"] = NnmDatabase.LicenseNames.ToDictionary(n => n, n => "Notice\n" + n + "\nhttps://example.invalid");
            var withNotices = new NnmDatabase(Bytes(licensed));
            Check(withNotices.Notices.Str("sources/luma-license.md").Contains("\nhttps://"), "plain text attribution links preserved");
            var missing = Fixture();
            missing["data_version"] = 2;
            Check(!new NnmDatabase(Bytes(missing)).Covers(withNotices), "cannot drop notices");
            var steam = new GameEntry { Id = "42", Store = "Steam", Name = "Different display name" };
            var manual = new GameEntry { Store = "Manual", Name = "Fixture" };
            Check(db.Match(steam, null).Str("game_id") == "fixture" && db.Match(steam, "test.EXE") != null, "stable Steam identity");
            Check(db.Match(steam, "other.exe") == null && db.Match(manual, null) == null, "no conflicting executable or display-name match");
            Check(db.Match(manual, Path.Combine(root, "TEST.exe")).Rows("settings").Single().Str("zh") == "开启 TAA", "unique basename and localized settings");
            steam.Id = "43";
            Check(db.Match(steam, "Test.exe") == null && db.Reports("fixture").Single().Str("report_id") == "test", "conflicting Steam identity and linked report");
            var other = Fixture().Rows("games").Single();
            other["game_id"] = "other";
            other["app_id"] = null;
            other["rule_ids"] = new object[0];
            first["games"] = new object[] { first.Rows("games").Single(), other };
            Check(new NnmDatabase(Bytes(first)).Match(manual, "test.exe") == null, "ambiguous basename");
            Reject(() => NnmDatabase.ParseObject(NnmDatabase.Utf8.GetBytes("{\"schema_version\":2,\"schema_version\":1}"), 100), "duplicate JSON key");
            Reject(() => new NnmDatabase(new byte[] { 0x7b, 0x7d }), "missing catalog fields");
            var invalid = Fixture();
            invalid.Rows("rules").Single().Rows("fields").Single().Obj("confidence")["source"] = "community";
            Reject(() => new NnmDatabase(Bytes(invalid)), "forged community confirmation");
            var revoked = Fixture();
            revoked["data_version"] = 2;
            revoked["revocations"] = new[] { new { rule_id = "motion", revision = 1, reason = "withdrawn" } };
            Reject(() => new NnmDatabase(Bytes(revoked)), "revoked revision");
            revoked["rules"] = new object[0];
            revoked.Rows("games").Single()["rule_ids"] = new string[0];
            var second = new NnmDatabase(Bytes(revoked));
            Check(second.Covers(db) && !db.Covers(second), "explicit revocation supersedes older snapshot");
            var changed = Fixture();
            changed["data_version"] = 3;
            changed.Rows("reports").Single()["notes"] = "Altered";
            var conflict = new NnmDatabase(Bytes(changed));
            Check(!conflict.Covers(db) && NnmDatabaseCache.Choose(conflict, second) == null, "immutable reports and divergent history");
            string cache = Path.Combine(root, "Database");
            string file = Path.Combine(cache, "scene-feed.json");
            string stamp = Path.Combine(cache, "scene-feed.etag");
            Check(NnmDatabaseCache.Load(cache, db) == db, "cold offline baseline");
            var installed = NnmDatabaseCache.Refresh(cache, db, tag => {
                Check(tag == null, "no cold validator");
                return Tuple.Create(Bytes(Fixture()), "W/\"cold\"");
            });
            Check(installed.Version == 1 && NnmDatabaseCache.ReadTag(cache, installed) == "W/\"cold\"", "version and SHA-bound ETag");
            File.WriteAllText(stamp, "1\n" + installed.Digest + "\n\"ok\"\r\nInjected: no");
            Check(NnmDatabaseCache.ReadTag(cache, installed) == null, "invalid ETag never reused");
            File.WriteAllText(stamp, "1\n" + new string('a', 64) + "\n\"bad\"");
            Check(NnmDatabaseCache.ReadTag(cache, installed) == null, "mismatched digest never reused");
            var raced = NnmDatabaseCache.Refresh(cache, db, tag => {
                NnmDatabaseCache.Refresh(cache, db, prior => Tuple.Create(Bytes(revoked), "\"new\""));
                return Tuple.Create(Bytes(Fixture()), "\"old\"");
            });
            Check(raced.Version == 2 && NnmDatabaseCache.ReadTag(cache, raced) == "\"new\"", "concurrent writer wins before stale download");
            var warm = NnmDatabaseCache.Refresh(cache, db, tag => { Check(tag == "\"new\"", "conditional GET"); return null; });
            Check(warm.Version == 2, "cached data on no change");
            NnmDatabaseCache.Refresh(cache, db, tag => Tuple.Create(new byte[] { 1, 2 }, "\"broken\""));
            NnmDatabaseCache.Refresh(cache, db, tag => Tuple.Create(Bytes(changed), "\"changed\""));
            Check(File.ReadAllBytes(file).SequenceEqual(Bytes(revoked)), "invalid updates cannot erase ledger");
            File.WriteAllText(file, "{\"schema_version\":2}");
            try { NnmDatabaseCache.Refresh(cache, db, tag => Tuple.Create(Bytes(revoked), "\"old\"")); }
            catch (NotSupportedException) { }
            Check(File.ReadAllText(file) == "{\"schema_version\":2}", "preserve future schema");
        }

        static void SharedRules()
        {
            var sample = Fixture();
            var game = sample.Rows("games").Single();
            var rule = sample.Rows("rules").Single();
            var untested = Fixture().Rows("games").Single();
            untested["game_id"] = "untested";
            untested["app_id"] = untested["engine"] = null;
            untested["executables"] = untested["platforms"] = untested["apis"] = untested["routes"] =
                untested["settings"] = new object[0];
            sample["games"] = new object[] { game, untested };
            sample["reports"] = new object[0];
            game["apis"] = new[] { "dx11", "dx12" };
            rule["rule_id"] = "shared-input";
            game["rule_ids"] = untested["rule_ids"] = new[] { "shared-input" };
            var setting = game.Rows("settings").Single();
            setting["fields"] = new[] { "color", "pass" };
            setting["evidence_ids"] = new object[0];
            rule["game_id"] = null;
            rule["engine"] = "Shared";
            rule["settings"] = new object[0];
            var match = rule.Obj("match");
            match["scope"] = "shader";
            match["routes"] = new[] { "native", "bridge" };
            match["stage"] = "ps";
            match["pass"] = "taa";
            match["shader"] = new { algorithm = "crc32", hash = "12ab34cd" };
            var field = rule.Rows("fields").Single();
            field["field"] = "color";
            field["method"] = "shader.srv";
            field["value"] = "srv";
            field["words"] = new[] { 0 };
            field["format"] = 0;
            var confidence = field.Obj("confidence");
            confidence["state"] = "learning";
            confidence["source"] = "hint";
            confidence["score"] = confidence["verified_sessions"] = 0;
            confidence["last_verified_at"] = null;
            confidence["evidence_ids"] = new object[0];
            var database = new NnmDatabase(Bytes(sample));
            var steam = new GameEntry { Store = "Steam", Id = "42" };
            Check(database.Match(steam, null).Str("game_id") == "fixture" && !database.Reports("fixture").Any(),
                "shared color hint does not imply a tested game or a second API result");
            Check(database.Match(new GameEntry { Store = "Manual", Name = "Fixture" }, "unknown.exe") == null &&
                !database.Reports("untested").Any(), "no identity inferred from an untested shader reference");
            rule["game_id"] = "fixture";
            rule["engine"] = "Unity";
            Reject(() => new NnmDatabase(Bytes(sample)), "shader scope cannot share a game-specific rule");
            rule["game_id"] = null;
            match.Remove("scope");
            Reject(() => new NnmDatabase(Bytes(sample)), "engine sharing still requires an engine match");
            untested["engine"] = "Unity";
            Check(new NnmDatabase(Bytes(sample)).Match(steam, null) != null, "shared engine rule remains supported");
            var report = Fixture().Rows("reports").Single();
            var packet = ObjectOf(new { schema_version = 1, report, rules = sample["rules"] });
            Reject(() => new NnmCompatibilityReport(packet, true, false), "a game report cannot propose a global engine rule");
            var local = packet.Rows("rules").Single();
            local["game_id"] = "fixture";
            local.Obj("match")["device_id"] = "private";
            var proposal = new NnmCompatibilityReport(packet, true, false);
            Check(!proposal.Json.Contains("private") && proposal.Json.Contains("shader.srv"), "local color proposal still redacts private fields");
            packet.Obj("report")["route"] = "bridge";
            Reject(() => new NnmCompatibilityReport(packet, true, false), "supported routes do not override the observed route");
        }

        static void CarrierScope(string root)
        {
            var catalog = Fixture();
            var report = catalog.Rows("reports").Single();
            var rule = catalog.Rows("rules").Single();
            report["route"] = "carrier";
            rule["route"] = "bridge";
            var field = rule.Rows("fields").Single();
            field["field"] = "layers";
            field["value"] = field["method"] = "layer.picture";
            field["format"] = 28;
            field["words"] = new object[] { 3, 0 };
            field.Obj("confidence")["state"] = "learning";
            var packet = new Dictionary<string,object> { { "report", report }, { "rules", catalog["rules"] } };
            var proposal = new NnmCompatibilityReport(packet, true, false);
            var read = NnmCompatibilityReport.Parse(proposal.Bytes, "fixture");
            Check(read.Obj("report").Str("route") == "carrier" && read.Rows("rules").Single().Str("route") == "bridge",
                "Carrier report preserves Bridge layer provenance");
            proposal.Save(Path.Combine(root, "carrier-report.json"));
            Check(new NnmDatabase(Bytes(catalog)).Reports("fixture").Single().Str("route") == "carrier",
                "Carrier linked evidence remains readable in catalog");
            field.Obj("confidence")["state"] = "confirmed";
            Reject(() => new NnmDatabase(Bytes(catalog)), "Carrier alone cannot confirm the Bridge reader");
            field.Obj("confidence")["state"] = "learning";
            report["game_build"] = "build-1";
            Reject(() => new NnmCompatibilityReport(packet, true, false), "unmatched Bridge build");
            rule["game_build"] = "build-1";
            Check(new NnmCompatibilityReport(packet, true, false).GameId == "fixture", "matching explicit Bridge build");
            report["api"] = null;
            Reject(() => new NnmCompatibilityReport(packet, true, false), "unknown Carrier API");
            report["api"] = "dx12";
            Reject(() => new NnmDatabase(Bytes(catalog)), "cross-API Bridge evidence");
            report["api"] = "dx11";
            report["route"] = "bridge";
            rule["route"] = "carrier";
            Reject(() => new NnmCompatibilityReport(packet, true, false), "reverse Carrier attribution");
            Reject(() => new NnmDatabase(Bytes(catalog)), "reverse Carrier catalog link");
            report["route"] = "carrier";
            rule["route"] = "bridge";
            rule["game_id"] = "another-game";
            Reject(() => new NnmCompatibilityReport(packet, true, false), "cross-game Carrier attribution");
            report["route"] = null;
            rule["game_id"] = "fixture";
            Reject(() => new NnmCompatibilityReport(packet, true, false), "unknown report route");
        }

        static void Reports(string root)
        {
            var catalog = Fixture();
            var report = catalog.Rows("reports").Single();
            var raw = ObjectOf(new { schema_version = 1, report, rules = catalog["rules"] });
            report = raw.Obj("report");
            report["notes"] = "example@invalid.test\nuser_id=private123 ghp_dummytoken token=fake";
            report.Obj("settings")["device_id"] = "private-device";
            report.Obj("settings")["example"] = @"C:\Users\private\test.ini";
            report.Obj("hardware")["gpu"] = "Sample graphics";
            report.Obj("hardware")["driver"] = "32.0.15.123";
            raw.Rows("rules").Single().Obj("match")["nested"] = new Dictionary<string,object> {
                { "password", "private" }, { "note", "steam_id=private" }
            };
            var minimal = new NnmCompatibilityReport(raw, false, false);
            Check(!minimal.Json.Contains("private") && !minimal.Json.Contains("invalid.test") && !minimal.Json.Contains("dummytoken") &&
                !minimal.Json.Contains("fake") && !minimal.Json.Contains("Sample graphics") && !minimal.Json.Contains("motion.decode"), "privacy and opt-in fields");
            var detailed = new NnmCompatibilityReport(raw, true, true);
            var imported = NnmCompatibilityReport.Parse(detailed.Bytes, "fixture");
            Check(imported.Obj("report").Obj("hardware").Str("driver") == "32.0.15.123", "preserve dotted driver version");
            Check(!detailed.Json.Contains("private") && detailed.Json.Contains("Sample graphics") &&
                detailed.Json.Contains("motion.decode") && !detailed.Json.Contains("confirmed"), "nested redaction and untrusted rule proposal");
            Reject(() => NnmCompatibilityReport.Parse(detailed.Bytes, "other"), "foreign game proposal");
            imported.Obj("report")["api"] = "dx12";
            Reject(() => new NnmCompatibilityReport(imported, true, true), "rule scope conflict");
            string body;
            string draft = minimal.Draft(out body);
            Check(body == null && draft.StartsWith("https://github.com/williamstosh/NR-Nexus-Database/issues/new?title=") &&
                Uri.UnescapeDataString(draft).Contains(minimal.Json) && draft.Length <= 2000, "prefilled Issue without posting");
            report["notes"] = new string('界', 1500);
            var longForm = new NnmCompatibilityReport(raw, true, true);
            Check(!longForm.Draft(out body).Contains("&body=") && body.Contains(longForm.Json), "explicit clipboard fallback for long report");
            var rendered = NnmCompatibilityReport.Parse(NnmDatabase.Utf8.GetBytes(detailed.Preview), "fixture");
            Check(detailed.Preview.Contains("\r\n") && new NnmCompatibilityReport(rendered, true, true).Preview == detailed.Preview, "editable preview remains stable after redaction");
            string path = Path.Combine(root, "兼容性报告.json");
            detailed.Save(path);
            Check(File.ReadAllBytes(path).SequenceEqual(detailed.Bytes), "atomic offline JSON round trip with Unicode path");
            Reject(() => minimal.Save(Path.Combine(root, "scene-feed.json")), "protect snapshot from export");
            var parsed = NnmCompatibilityReport.Parse(File.ReadAllBytes(path), "fixture");
            parsed.Obj("report")["notes"] = "password=unexpected";
            Check(!new NnmCompatibilityReport(parsed, true, true).Json.Contains("unexpected"), "sanitize after preview edits");
        }

        static void Locales(string root)
        {
            string[] labels = { "Compatibility", "Recommended settings", "Submit compatibility report", "Compatibility reports",
                "Game ID (e.g. the-forest)", "Works", "Partly works", "Does not work", "Off", "Include local rules",
                "Notes (optional, no personal details)", "Import report", "Route", "Preview report", "Save JSON locally", "Open GitHub draft",
                "Opening a draft sends its contents to GitHub. You decide whether to publish it.", "Database licenses", "Render resolution" };
            foreach (string code in NnmLanguage.Codes) {
                var language = new NnmLanguage(code);
                Check(labels.All(key => language.Has(key) && language.T(key).Length > 0), "localized report labels " + code);
            }
            // No Show, Loaded, inventory discovery, web request or desktop input.
            var window = new NnmWindow(root, root, null, false, root, null);
            var field = typeof(NnmWindow).GetField("compatibility", BindingFlags.Instance | BindingFlags.NonPublic);
            var button = (Button)field.GetValue(window);
            button.Measure(new Size(140, Double.PositiveInfinity));
            Check(!button.IsEnabled && button.DesiredSize.Width <= 140 && AutomationProperties.GetName(button).Length > 0,
                "detached narrow compatibility control and accessible name");
        }

        [STAThread]
        static int Main(string[] args)
        {
            try {
                var baseline = new NnmDatabase(File.ReadAllBytes(args[1]));
                Check(NnmDatabaseCache.Baseline(null).Digest == baseline.Digest, "offline resource matches distribution");
                if (baseline.Notices != null)
                    Check(NnmDatabase.LicenseNames.All(n => baseline.Notices.Str(n).Length > 0), "actual license texts");
                int manager = Array.IndexOf(args, "--manager");
                if (manager >= 0) {
                    using (var resource = Assembly.LoadFile(args[manager + 1]).GetManifestResourceStream("NNM.Database"))
                        Check(NnmAssets.Hash(resource).ToLowerInvariant() == baseline.Digest, "built Manager embeds identical snapshot");
                }
                int proposal = Array.IndexOf(args, "--proposal");
                if (proposal >= 0) {
                    var imported = NnmCompatibilityReport.Parse(File.ReadAllBytes(args[proposal + 1]), null);
                    var clean = new NnmCompatibilityReport(imported, true, true);
                    Check(NnmDatabase.Same(imported, NnmCompatibilityReport.Parse(clean.Bytes, clean.GameId)), "plugin report round trip");
                    clean.Save(Path.Combine(args[0], "plugin-report.json"));
                }
                Snapshot(args[0]);
                SharedRules();
                CarrierScope(args[0]);
                Reports(args[0]);
                Locales(args[0]);
                Console.WriteLine("TOTAL " + count);
                return 0;
            } catch (Exception ex) { Console.WriteLine(ex); return 1; }
        }
    }
}
