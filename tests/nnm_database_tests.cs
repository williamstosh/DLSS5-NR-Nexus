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

        static void CalibrationReports(string root)
        {
            const string eventId = "0123456789abcdef0123456789abcdef";
            const string digest = "1b19e4ff1b98063561489a22be92324fb49ba0337f23f4ed6ee3474468d46177";
            var fixture = Fixture();
            var packet = ObjectOf(new { schema_version = 1, report = fixture.Rows("reports").Single(), rules = fixture["rules"] });
            var rule = packet.Rows("rules").Single();
            packet.Obj("report")["game_id"] = rule["game_id"] = "the-forest";
            rule["layout"] = "3d9e8eea2a948e84";
            rule["settings"] = new object[0];
            rule.Rows("fields").Single().Obj("confidence")["evidence_ids"] =
                new[] { "test", "verified-calibration-" + new string('f', 64) };
            var proof = new Dictionary<string,object> {
                { "event_id", eventId }, { "digest", digest }, { "field", "motion" }, { "outcome", "proof" }
            };
            var match = rule.Obj("match");
            match.Clear();
            match["calibrations"] = new object[] { proof };
            var imported = NnmCompatibilityReport.Parse(Bytes(packet), "the-forest");
            var preview = new NnmCompatibilityReport(imported, true, false);
            var edited = NnmCompatibilityReport.Parse(NnmDatabase.Utf8.GetBytes(preview.Preview), "the-forest");
            edited.Obj("report")["notes"] = "Edited note";
            var saved = new NnmCompatibilityReport(edited, true, false);
            string path = Path.Combine(root, "calibration-report.json");
            saved.Save(path);
            var reloaded = NnmCompatibilityReport.Parse(File.ReadAllBytes(path), "the-forest");
            var proposed = reloaded.Rows("rules").Single();
            var confidence = proposed.Rows("fields").Single().Obj("confidence");
            Check(NnmDatabase.Same(proof, proposed.Obj("match").Rows("calibrations").Single()) &&
                reloaded.Obj("report").Str("notes") == "Edited note" &&
                new NnmCompatibilityReport(reloaded, true, false).Bytes.SequenceEqual(saved.Bytes),
                "anonymous calibration survives preview, editing, save and re-export");
            Check(!saved.Json.Contains("verified-calibration-") &&
                confidence.Str("state") == "learning" && confidence.Str("source") == "community" &&
                confidence.Str("score") == "0" && confidence.Str("verified_sessions") == "0",
                "a submitted proof never credits a session");
            var minimal = new NnmCompatibilityReport(reloaded, false, false);
            Check(!minimal.Preview.Contains("calibrations") && !minimal.Json.Contains(eventId) && !minimal.Json.Contains(digest),
                "calibrations require explicit local rules");
            proof["outcome"] = "conflict";
            match["calibrations"] = new object[] { proof, proof };
            var conflicts = NnmCompatibilityReport.Parse(Bytes(packet), "the-forest");
            Check(conflicts.Rows("rules").Single().Obj("match").Rows("calibrations").Count(r => NnmDatabase.Same(r, proof)) == 2,
                "conflicts and repeats stay untrusted for offline review");
            foreach (string key in new[] { "event_id", "digest", "field", "outcome" }) {
                object before = proof[key];
                proof[key] = key == "field" ? "depth" : key == "outcome" ? "passed" : ((string)before).ToUpperInvariant();
                Reject(() => new NnmCompatibilityReport(packet, true, false), "invalid calibration " + key);
                proof[key] = before;
            }
            proof["extra"] = "unexpected";
            Reject(() => new NnmCompatibilityReport(packet, true, false), "unexpected calibration metadata");
        }

        static void ReviewedCalibrations()
        {
            string review = "verified-calibration-" + new string('a', 64);
            var catalog = Fixture();
            var rule = catalog.Rows("rules").Single();
            var confidence = rule.Rows("fields").Single().Obj("confidence");
            var report = catalog.Rows("reports").Single();
            report["source"] = "community";
            Reject(() => new NnmDatabase(Bytes(catalog)), "community report alone is unverified");
            confidence["evidence_ids"] = new[] { review };
            Reject(() => new NnmDatabase(Bytes(catalog)), "review without a matching report");
            confidence["evidence_ids"] = new[] { "test", review.Substring(0, review.Length - 1) };
            Reject(() => new NnmDatabase(Bytes(catalog)), "truncated review digest");
            confidence["evidence_ids"] = new[] { "test", review };
            var alias = new Dictionary<string,object>(report);
            alias["report_id"] = review;
            catalog["reports"] = new object[] { report, alias };
            Reject(() => new NnmDatabase(Bytes(catalog)), "report ID cannot double as a review digest");
            catalog["reports"] = new object[] { report };
            Check(new NnmDatabase(Bytes(catalog)).Reports("fixture").Single().Str("source") == "community",
                "verified community evidence retains its original source");
            confidence["verified_sessions"] = 0;
            Reject(() => new NnmDatabase(Bytes(catalog)), "review with no sessions");
            confidence["verified_sessions"] = 1;
            confidence["source"] = "upstream";
            Reject(() => new NnmDatabase(Bytes(catalog)), "review requires Nexus attribution");
            rule["sources"] = new[] { new { project = "fixture", commit = new string('a', 40), path = "reader.cpp",
                license = "MIT", extractor = "fixture", version = 1 } };
            Reject(() => new NnmDatabase(Bytes(catalog)), "review alone is not upstream equivalence");
            confidence["evidence_ids"] = new[] { "test", review, "upstream-reader" };
            Check(new NnmDatabase(Bytes(catalog)).Version == 1, "independent upstream evidence remains valid");
            confidence["evidence_ids"] = new[] { "test", review };
            alias["source"] = "upstream";
            catalog["reports"] = new object[] { report, alias };
            Check(new NnmDatabase(Bytes(catalog)).Reports("fixture").Count() == 2,
                "an upstream report with a digest-shaped ID remains a report");
            catalog["reports"] = new object[] { report };
            confidence["source"] = "nexus";
            report["api"] = null;
            Reject(() => new NnmDatabase(Bytes(catalog)), "unknown API cannot establish a measurement");
            report["api"] = "dx11";
            rule["game_build"] = "build-1";
            Reject(() => new NnmDatabase(Bytes(catalog)), "unknown build cannot match a specific calibration");
            report["game_build"] = "build-1";
            report["route"] = "carrier";
            Reject(() => new NnmDatabase(Bytes(catalog)), "Carrier cannot verify a native measurement");
            rule["route"] = "bridge";
            Check(new NnmDatabase(Bytes(catalog)).Reports("fixture").Single().Str("route") == "carrier",
                "offline review can verify a linked Bridge source");
            report["source"] = "nexus";
            Reject(() => new NnmDatabase(Bytes(catalog)), "a Carrier receipt cannot verify a Bridge reader");
        }

        static void ReviewedEngineRule()
        {
            var catalog = Fixture();
            var game = catalog.Rows("games").Single();
            var report = catalog.Rows("reports").Single();
            var rule = catalog.Rows("rules").Single();
            // The offline reviewer matched the same reader and layout in
            // two titles. The manager must keep the reports game-specific.
            rule["game_id"] = null;
            rule.Obj("match")["engine_version"] = game["engine_version"] = "2021.3.33f1";
            rule["settings"] = game["settings"] = new object[0];
            var other = new Dictionary<string,object>(game);
            other["game_id"] = "other";
            other["app_id"] = "43";
            other["executables"] = new[] { "Other.exe" };
            report["source"] = "community";
            var second = new Dictionary<string,object>(report);
            second["game_id"] = other["game_id"];
            second["report_id"] = "second";
            catalog["games"] = new object[] { game, other };
            catalog["reports"] = new object[] { report, second };
            rule.Rows("fields").Single().Obj("confidence")["evidence_ids"] =
                new[] { "test", "second", "verified-calibration-" + new string('a', 64),
                        "verified-calibration-" + new string('b', 64) };
            var db = new NnmDatabase(Bytes(catalog));
            Check(db.Reports("fixture").Single().Str("report_id") == "test" &&
                db.Reports("other").Single().Str("report_id") == "second",
                "reviewed engine rule accepts matching games while keeping each report separate");

            rule["route"] = "bridge";
            report["route"] = second["route"] = "carrier";
            report["game_build"] = "first-build";
            second["game_build"] = "second-build";
            Check(new NnmDatabase(Bytes(catalog)).Reports("fixture").Single().Str("route") == "carrier",
                "Carrier can convey reviewed Bridge evidence for the same engine version");
            rule.Obj("match")["scope"] = "engine";
            Check(new NnmDatabase(Bytes(catalog)).Reports("other").Single().Str("route") == "carrier",
                "explicit engine scope preserves the second Bridge calibration");
            var packet = new Dictionary<string,object> { { "report", report }, { "rules", catalog["rules"] } };
            Reject(() => new NnmCompatibilityReport(packet, true, false), "raw Carrier proposals still require a game-specific Bridge source");
            other["engine_version"] = "2021.3.34f1";
            Reject(() => new NnmDatabase(Bytes(catalog)), "all Bridge evidence must match the reviewed engine version");
            other["engine_version"] = game["engine_version"];
            second["source"] = "nexus";
            Reject(() => new NnmDatabase(Bytes(catalog)), "ordinary Carrier consumption cannot support an engine Bridge link");
            second["source"] = "community";
            rule.Rows("fields").Single().Obj("confidence")["evidence_ids"] = new[] { "test", "second" };
            Reject(() => new NnmDatabase(Bytes(catalog)), "unreviewed Carrier reports cannot confirm an engine Bridge rule");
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
                "Opening a draft sends its contents to GitHub. You decide whether to publish it.", "Database licenses", "Render resolution", "You can make Nexus smarter, too!", "Contribute my game results", "No new results to contribute.",
                "Results received for private review.", "Saved locally. Online intake is not configured.", "Contribution details",
                "Cancel pending upload", "Export pending results", "Manual report options", "Calibration events", "Historical results waiting for game identity" };
            foreach (string code in NnmLanguage.Codes) {
                var language = new NnmLanguage(code);
                Check(labels.All(key => language.Has(key) && language.T(key).Length > 0), "localized report labels " + code);
            }
            // No Show, Loaded, inventory discovery, web request or desktop input.
            var window = new NnmWindow(root, root, null, false, root, null);
            var field = typeof(NnmWindow).GetField("compatibility", BindingFlags.Instance | BindingFlags.NonPublic);
            var button = (Button)field.GetValue(window);
            button.Measure(new Size(140, Double.PositiveInfinity));
            Check(button.IsEnabled && button.DesiredSize.Width <= 140 && AutomationProperties.GetName(button).Length > 0,
                "cross-game compatibility control enabled, narrow layout and accessible name");
        }


        static void WriteContributionSummary(string root, string game, string api, string route)
        {
            var report = NnmCompatibilityReport.New(game, "3.0.0", api, route).Obj("report");
            report.Remove("notes");
            report.Obj("results").Obj("sr")["status"] = "passed";
            report.Obj("results").Obj("sr")["depth"] = "native";
            var identity = new Dictionary<string, object> {
                { "platform", "steam" }, { "app_id", game == "first-game" ? "100" : "200" },
                { "executable", game + ".exe" }, { "exe_version", "1.0" }
            };
            var observation = new Dictionary<string, object> {
                { "consumer", "sr" }, { "field", "depth" }, { "requested", true },
                { "actual", true }, { "source", "native" }, { "status", "consumed" }
            };
            var summary = new Dictionary<string, object> {
                { "report", report }, { "identity", identity }, { "observations", new object[] { observation } }
            };
            var logical = new Dictionary<string, object>(summary) { { "rules", new object[0] } };
            var fragment = new Dictionary<string, object> {
                { "report_id", report.Str("report_id") },
                { "object_digest", NnmAssets.HashText(NnmDatabase.Canonical(logical) + "\n").ToLowerInvariant() },
                { "part_index", 0 }, { "part_count", 1 }, { "kind", "summary" }, { "value", summary }
            };
            string payload = NnmDatabase.Canonical(fragment) + "\n";
            string id = Guid.NewGuid().ToString("N");
            var record = new Dictionary<string, object> {
                { "record_id", id }, { "digest", NnmAssets.HashText(payload).ToLowerInvariant() }, { "payload", payload }
            };
            var index = new Dictionary<string, object> { { "schema", 1 }, { "parts", new object[] { id } } };
            Directory.CreateDirectory(Path.Combine(root, "parts"));
            Directory.CreateDirectory(Path.Combine(root, "observations"));
            File.WriteAllText(Path.Combine(root, "parts", id + ".json"), NnmDatabase.Canonical(record) + "\n", NnmDatabase.Utf8);
            File.WriteAllText(Path.Combine(root, "observations", fragment.Str("object_digest") + ".json"),
                NnmDatabase.Canonical(index) + "\n", NnmDatabase.Utf8);
        }

        static T ControlOf<T>(DependencyObject parent, string name) where T : FrameworkElement
        {
            var match = parent as T;
            if (match != null && match.Name == name) return match;
            foreach (var child in LogicalTreeHelper.GetChildren(parent).OfType<DependencyObject>()) {
                var result = ControlOf<T>(child, name);
                if (result != null) return result;
            }
            return null;
        }

        sealed class FixtureContext : System.Threading.SynchronizationContext
        {
            readonly System.Collections.Concurrent.ConcurrentQueue<Action> continuations =
                new System.Collections.Concurrent.ConcurrentQueue<Action>();
            public override void Post(System.Threading.SendOrPostCallback callback, object state)
            {
                continuations.Enqueue(() => callback(state));
            }
            internal void Drain()
            {
                Action action;
                while (continuations.TryDequeue(out action)) action();
            }
        }

        static void AwaitUi(Func<bool> condition)
        {
            var context = (FixtureContext)System.Threading.SynchronizationContext.Current;
            var until = DateTime.UtcNow.AddSeconds(12);
            while (!condition()) {
                context.Drain();
                if (DateTime.UtcNow > until) throw new InvalidOperationException("Timed out waiting for the contribution control.");
                System.Threading.Thread.Sleep(15);
            }
        }
        static void CommunityUi(string root)
        {
            var directory = Path.Combine(root, "community-wpf");
            WriteContributionSummary(directory, "first-game", "dx11", "native");
            WriteContributionSummary(directory, "second-game", "dx12", "carrier");
            var store = new NnmCommunity(directory, true);
            Check(store.Preview().Games == 2 && store.Preview().ObservationCount == 2 &&
                store.Preview().Pending == 0, "two real-shaped anonymous game observations in shared local store");
            var manager = new NnmWindow(root, root, null, false, root, null);
            int calls = 0;
            var dialog = new Window();
            var body = new StackPanel();
            dialog.Content = body;
            manager.AddContribution(dialog, body, store, wire => {
                System.Threading.Interlocked.Increment(ref calls);
                return AcceptSyntheticBatch(wire);
            });
            var previousContext = System.Threading.SynchronizationContext.Current;
            System.Threading.SynchronizationContext.SetSynchronizationContext(new FixtureContext());
            dialog.RaiseEvent(new RoutedEventArgs(FrameworkElement.LoadedEvent, dialog));
            try {
                var submit = ControlOf<Button>(body, "SendAnonymousGameResults");
                var count = ControlOf<TextBlock>(body, "CommunityCounts");
                var status = ControlOf<TextBlock>(body, "CommunityStatus");
                var details = ControlOf<Expander>(body, "ContributionDetails");
                AwaitUi(() => submit.IsEnabled);
                Check(!String.IsNullOrEmpty(AutomationProperties.GetName(submit)) && count.Text.Contains("2"), "production contribution controls accessible and count both games");
                details.IsExpanded = true;
                var list = (StackPanel)details.Content;
                AwaitUi(() => list.Children.OfType<TextBlock>().Any(t => t.Text.Contains("first-game")) &&
                    list.Children.OfType<TextBlock>().Any(t => t.Text.Contains("second-game")));
                Check(!body.Children.OfType<TextBox>().Any(), "read-only details and no required form");
                submit.RaiseEvent(new RoutedEventArgs(Button.ClickEvent, submit));
                AwaitUi(() => calls > 0 && store.Preview().Received == 2 && !submit.IsEnabled);
                var language = (NnmLanguage)typeof(NnmWindow).GetField("lang", BindingFlags.Instance | BindingFlags.NonPublic).GetValue(manager);
                AwaitUi(() => status.Text == language.T("Results received for private review."));
                Check(calls == 1 && store.Preview().Records == 0 && store.Preview().Pending == 0,
                    "one actual WPF command receives both games through the shared queue");
                Check(!submit.IsEnabled, "no duplicate send of already received results");
            } finally { System.Threading.SynchronizationContext.SetSynchronizationContext(previousContext); dialog.Close(); manager.Close(); }
        }


        static CommunityResponse AcceptSyntheticBatch(string wire)
        {
            var batch = NnmDatabase.ParseObject(NnmDatabase.Utf8.GetBytes("{\"schema_version\":1,\"batch\":" + wire + "}"),
                512 * 1024).Obj("batch");
            var rows = batch.Rows("records").Select(r => (object)new Dictionary<string,object> {
                { "record_id", r.Str("record_id") }, { "digest", r.Str("digest") }, { "status", "accepted" }
            }).ToArray();
            var receipt = new Dictionary<string,object> {
                { "intake_schema", 1 }, { "dataset", "scene-feed" }, { "batch_id", batch.Str("batch_id") },
                { "digest", batch.Str("digest") }, { "receipt_id", Guid.NewGuid().ToString("N") },
                { "status", "received" }, { "records", rows }
            };
            return new CommunityResponse { Code = 200, Body = NnmDatabase.Canonical(receipt) + "\n" };
        }

        static void CommunityStates(string root)
        {
            var languageField = typeof(NnmWindow).GetField("lang", BindingFlags.Instance | BindingFlags.NonPublic);
            var manager = new NnmWindow(root, root, null, false, root, null);
            var language = (NnmLanguage)languageField.GetValue(manager);
            var previous = System.Threading.SynchronizationContext.Current;
            System.Threading.SynchronizationContext.SetSynchronizationContext(new FixtureContext());
            try {
                // No Show or input desktop: measure the production WPF tree
                // at a narrow usable width in every supported language.
                foreach (var locale in NnmLanguage.Codes) {
                    language.Set(locale);
                    var narrowDialog = new Window();
                    var narrowBody = new StackPanel();
                    narrowDialog.Content = narrowBody;
                    manager.AddContribution(narrowDialog, narrowBody, new NnmCommunity(Path.Combine(root, "community-narrow"), true));
                    narrowBody.Measure(new Size(310, Double.PositiveInfinity));
                    narrowBody.Arrange(new Rect(0, 0, 310, narrowBody.DesiredSize.Height));
                    var send = ControlOf<Button>(narrowBody, "SendAnonymousGameResults");
                    var details = ControlOf<Expander>(narrowBody, "ContributionDetails");
                    Check(narrowBody.DesiredSize.Width <= 310 && send.DesiredSize.Width <= 310 &&
                        AutomationProperties.GetName(send) == language.T("Contribute my game results") &&
                        AutomationProperties.GetName(details) == language.T("Contribution details"), "narrow contribution controls " + locale);
                    narrowDialog.Close();
                }

                var empty = new NnmCommunity(Path.Combine(root, "community-empty"), true);
                var dialog = new Window();
                var body = new StackPanel();
                dialog.Content = body;
                manager.AddContribution(dialog, body, empty);
                dialog.RaiseEvent(new RoutedEventArgs(FrameworkElement.LoadedEvent, dialog));
                var status = ControlOf<TextBlock>(body, "CommunityStatus");
                var submit = ControlOf<Button>(body, "SendAnonymousGameResults");
                AwaitUi(() => status.Text == language.T("No new results to contribute."));
                Check(!submit.IsEnabled, "empty contribution is explained and cannot issue a request");
                dialog.Close();

                var offlinePath = Path.Combine(root, "community-offline");
                WriteContributionSummary(offlinePath, "first-game", "dx11", "native");
                var offline = new NnmCommunity(offlinePath, true);
                dialog = new Window();
                body = new StackPanel();
                dialog.Content = body;
                manager.AddContribution(dialog, body, offline);
                dialog.RaiseEvent(new RoutedEventArgs(FrameworkElement.LoadedEvent, dialog));
                status = ControlOf<TextBlock>(body, "CommunityStatus");
                submit = ControlOf<Button>(body, "SendAnonymousGameResults");
                AwaitUi(() => submit.IsEnabled);
                submit.RaiseEvent(new RoutedEventArgs(Button.ClickEvent, submit));
                AwaitUi(() => status.Text == language.T("Saved locally. Online intake is not configured."));
                var cancel = ControlOf<Button>(body, "CancelCommunityUpload");
                var export = ControlOf<Button>(body, "ExportCommunityResults");
                Check(offline.Preview().Pending == 1 && offline.Preview().Received == 0 && export.IsEnabled && cancel.IsEnabled,
                    "unconfigured service leaves authorized results local and permits export or cancellation");
                cancel.RaiseEvent(new RoutedEventArgs(Button.ClickEvent, cancel));
                AwaitUi(() => status.Text == language.T("Upload cancelled. Unreceived results are kept locally."));
                Check(offline.Preview().State == "cancelled" && offline.Preview().Pending == 1 && export.IsEnabled,
                    "actual cancellation keeps unreceived data available for manual export");
                dialog.Close();

                var partialPath = Path.Combine(root, "community-partial");
                for (int i = 0; i < 17; ++i)
                    WriteContributionSummary(partialPath, i < 8 ? "first-game" : "second-game", "dx11", "native");
                var partial = new NnmCommunity(partialPath, true);
                int calls = 0;
                dialog = new Window();
                body = new StackPanel();
                dialog.Content = body;
                manager.AddContribution(dialog, body, partial, wire =>
                    System.Threading.Interlocked.Increment(ref calls) == 1 ? AcceptSyntheticBatch(wire) : new CommunityResponse { Code = 409 });
                dialog.RaiseEvent(new RoutedEventArgs(FrameworkElement.LoadedEvent, dialog));
                status = ControlOf<TextBlock>(body, "CommunityStatus");
                submit = ControlOf<Button>(body, "SendAnonymousGameResults");
                AwaitUi(() => submit.IsEnabled);
                submit.RaiseEvent(new RoutedEventArgs(Button.ClickEvent, submit));
                AwaitUi(() => status.Text == language.T("Some results are still pending. You can retry or export them."));
                var retry = ControlOf<Button>(body, "RetryCommunityResults");
                var result = partial.Preview();
                Check(calls == 2 && result.Received == 16 && result.Pending == 1 && retry.IsEnabled,
                    "partial batch failure shows pending without erasing valid receipts");
                dialog.Close();
            } finally {
                System.Threading.SynchronizationContext.SetSynchronizationContext(previous);
                manager.Close();
            }
        }


        static void StartupContribution(string root)
        {
            var directory = Path.Combine(root, "community-startup");
            var storePath = Path.Combine(directory, "Database", "Contribution");
            WriteContributionSummary(storePath, "first-game", "dx11", "native");
            var store = new NnmCommunity(storePath, true);
            var manager = new NnmWindow(directory, directory, null, false, root, null);
            var load = typeof(NnmWindow).GetMethod("LoadDatabase", BindingFlags.Instance | BindingFlags.NonPublic);
            var previous = System.Threading.SynchronizationContext.Current;
            System.Threading.SynchronizationContext.SetSynchronizationContext(new FixtureContext());
            try {
                var task = (System.Threading.Tasks.Task)load.Invoke(manager, null);
                AwaitUi(() => task.IsCompleted);
                task.GetAwaiter().GetResult();
                Check(store.Preview().Records == 1 && store.Preview().Pending == 0 &&
                    !File.Exists(Path.Combine(storePath, "active.json")), "Manager startup does not authorize a new observation");
            } finally {
                System.Threading.SynchronizationContext.SetSynchronizationContext(previous);
                manager.Close();
            }
        }


        static void HistoricalContributionUi(string root)
        {
            var managerRoot = Path.Combine(root, "h");
            var databaseRoot = Path.Combine(managerRoot, "Database");
            var learnedRoot = Path.Combine(databaseRoot, "Learned");
            Directory.CreateDirectory(learnedRoot);
            string[] executables = { "FixtureOne.exe", "FixtureTwo.exe" };
            string[] apps = { "123", "456" };
            string[] games = { "fixture-one", "fixture-two" };
            var profiles = games.Select((id, i) => new {
                game_id = id, name = new { en = id, zh = id }, app_id = apps[i],
                platforms = new[] { "steam" }, executables = new[] { executables[i] }, engine = "Unity",
                engine_version = (string)null, apis = new[] { "dx11" }, routes = new[] { "native" },
                settings = new object[0], rule_ids = new object[0]
            }).ToArray();
            var catalog = new NnmDatabase(Bytes(new { schema_version = 1, data_version = 1, games = profiles,
                rules = new object[0], reports = new object[0], revocations = new object[0] }));
            for (int i = 0; i < 2; ++i) {
                string priorId = "proof-000000000000006" + (i + 5);
                var events = new Dictionary<string,object> { { priorId, (i+1).ToString("x32") } };
                var learned = new { schema_version = 1, producer_build = "1.2.3.4", records = new[] {
                    new { api = "dx11", route = "native", field = "motion", method = "motion.decode",
                        format = 34, layout = "1234567890abcdef", value = "plain/uv/x-/y-", words = new int[0],
                        confidence = new { score = 88, state = "learning", source = "local",
                            layout = "1234567890abcdef", evidence_ids = new[] { "located", priorId },
                            last_verified_at = "2026-12-21", verified_sessions = 1, contradictions = 0 },
                        calibrations = events }
                }};
                string key = NnmAssets.HashText(executables[i].ToLowerInvariant() + "|" + apps[i] + "|1.2.3.4").ToLowerInvariant();
                File.WriteAllBytes(Path.Combine(learnedRoot, key + ".json"), Bytes(learned));
                if (i == 0)
                    File.WriteAllBytes(Path.Combine(learnedRoot, new string('c', 64) + ".json"), Bytes(learned));
            }
            var original = Directory.GetFiles(learnedRoot, "*.json").ToDictionary(f => f, f => File.ReadAllBytes(f));
            var store = new NnmCommunity(Path.Combine(databaseRoot, "Contribution"), true);
            var manager = new NnmWindow(managerRoot, managerRoot, null, false, managerRoot, null);
            typeof(NnmWindow).GetField("database", BindingFlags.Instance | BindingFlags.NonPublic).SetValue(manager, catalog);
            var dialog = new Window();
            var body = new StackPanel();
            dialog.Content = body;
            string sent = null;
            manager.AddContribution(dialog, body, store, wire => { sent = wire; return AcceptSyntheticBatch(wire); });
            var previous = System.Threading.SynchronizationContext.Current;
            System.Threading.SynchronizationContext.SetSynchronizationContext(new FixtureContext());
            dialog.RaiseEvent(new RoutedEventArgs(FrameworkElement.LoadedEvent, dialog));
            try {
                var submit = ControlOf<Button>(body, "SendAnonymousGameResults");
                var status = ControlOf<TextBlock>(body, "CommunityStatus");
                var counts = ControlOf<TextBlock>(body, "CommunityCounts");
                AwaitUi(() => submit.IsEnabled && store.Preview().Games == 2);
                var preview = store.Preview();
                var language = (NnmLanguage)typeof(NnmWindow).GetField("lang", BindingFlags.Instance | BindingFlags.NonPublic).GetValue(manager);
                Check(preview.Games == 2 && preview.RuleCount == 2 && preview.CalibrationCount == 2 &&
                    preview.ObservationCount == 0 && preview.Unassociated == 1 &&
                    counts.Text.Contains(language.T("Historical results waiting for game identity")),
                    "NNM-only exact old learned records automatically projected, unmatched remains local");
                Check(preview.Summaries.All(x => NnmDatabase.Features.All(f => x.Obj("report").Obj("results").Obj(f).Str("status") == "unknown")),
                    "historical candidates do not fabricate consumer success");
                submit.RaiseEvent(new RoutedEventArgs(Button.ClickEvent, submit));
                AwaitUi(() => status.Text == language.T("Results received for private review."));
                Check(store.Preview().Records == 0 && store.Preview().Received == 6 && sent != null &&
                    !sent.Contains("proof-000000000000") && !sent.Contains("tuple") &&
                    original.All(p => File.ReadAllBytes(p.Key).SequenceEqual(p.Value)),
                    "one NNM click receives historical rules, preserves private original bytes and anonymous event identities");
            } finally { System.Threading.SynchronizationContext.SetSynchronizationContext(previous); dialog.Close(); manager.Close(); }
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
                    var built = Assembly.LoadFile(args[manager + 1]);
                    using (var resource = built.GetManifestResourceStream("NNM.Database"))
                        Check(NnmAssets.Hash(resource).ToLowerInvariant() == baseline.Digest, "built Manager embeds identical snapshot");
                    var community = built.GetType("NexusSetup.NnmCommunity");
                    Check(community != null && community.GetMethod("Run", BindingFlags.Instance | BindingFlags.NonPublic) != null &&
                        community.GetMethod("Freeze", BindingFlags.Instance | BindingFlags.NonPublic) != null,
                        "built Manager contains the production shared contribution client");
                    Check(built.GetManifestResourceNames().Count(n => n.StartsWith("NNM.Lang.", StringComparison.Ordinal)) == NnmLanguage.Codes.Length - 1,
                        "built Manager contains every non-English language resource");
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
                CalibrationReports(args[0]);
                ReviewedCalibrations();
                ReviewedEngineRule();
                Reports(args[0]);
                Locales(args[0]);
                CommunityUi(args[0]);
                CommunityStates(args[0]);
                StartupContribution(args[0]);
                HistoricalContributionUi(args[0]);
                Console.WriteLine("TOTAL " + count);
                return 0;
            } catch (Exception ex) { Console.WriteLine(ex); return 1; }
        }
    }
}
