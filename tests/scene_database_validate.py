# Copyright (C) 2026. SPDX-License-Identifier: MIT
"""Send synthetic and optional public catalogs through the production v1 reader."""
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
from subprocess import run
import sys


def fixture():
    setting = dict(id="taa", fields=["motion"], en="TAA", zh="抗锯齿", evidence_ids=[])
    game = dict(game_id="sample", name=dict(en="Sample", zh="示例"), app_id="42", platforms=["steam"],
                executables=["Sample.exe"], engine="Engine", engine_version=None, apis=["dx11"],
                routes=["native"], settings=[setting], rule_ids=["velocity"])
    result = dict(status="unknown", motion=None, depth=None)
    report = dict(report_id="test", game_id="sample", date="2024-02-29", game_build="1",
                  nexus_build=None, hardware=dict(gpu=None, driver=None), api="dx11", route="native",
                  settings={"taa": True}, resolution=dict(render=[640, 480], output=None), hdr="unknown",
                  results={key: dict(result) for key in ("nr", "sr", "fg")}, metrics={"latency_ms": 0.5},
                  evidence_ids=[], source="nexus")
    confidence = dict(score=95, state="confirmed", source="nexus", evidence_ids=["test"], verified_sessions=1,
                      layout="0123456789abcdef", last_verified_at="2024-02-29", contradictions=0)
    field = dict(field="motion", method="future.reader", format=34, value="", words=[0, 2**32-1],
                 confidence=confidence)
    source = dict(project="sample", commit="a" * 40, path="example/source.hpp", license="MIT",
                  extractor="example", version=1)
    rule = dict(rule_id="velocity", revision=1, game_id="sample", engine="Engine", game_build="1",
                api="dx11", route="native", layout=confidence["layout"], match={}, fields=[field],
                settings=["taa"], sources=[source], history=[])
    return dict(schema_version=1, data_version=4, games=[game], reports=[report], rules=[rule], revocations=[])


def main(exe, sample=None):
    rows = []
    expected = []

    def add(description, obj, valid):
        rows.append(json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode())
        expected.append((description, obj["data_version"] if valid else 0))

    if sample:
        raw = Path(sample).read_bytes()
        doc = json.loads(raw)
        assert b"\n" not in raw.rstrip(b"\r\n")
        rows.append(raw.rstrip(b"\r\n"))
        expected.append(("public catalog", doc["data_version"]))
        print(f"Public input bytes={len(raw)} sha256={sha256(raw).hexdigest()} "
              f"games={len(doc['games'])} reports={len(doc['reports'])} rules={len(doc['rules'])}")

    original = fixture()
    add("future reader method does not disable the catalog", original, True)
    doc = deepcopy(original)
    doc["rules"][0]["game_id"] = None
    add("engine rule", doc, True)
    doc["rules"][0]["fields"][0]["confidence"].update(source="upstream", verified_sessions=0,
                                                      evidence_ids=["external-review"])
    add("reviewed source with independent evidence", doc, True)
    doc["rules"][0]["sources"].clear()
    add("missing source", doc, False)
    doc = deepcopy(original)
    doc["rules"][0]["fields"][0]["confidence"].update(source="community", score=94,
                                                      state="learning", verified_sessions=0)
    add("community learning", doc, True)
    doc["rules"][0]["fields"][0]["confidence"]["verified_sessions"] = 1
    add("unreviewed community sessions", doc, False)
    approval = "verified-calibration-" + "a" * 64
    doc = deepcopy(original)
    doc["reports"][0]["source"] = "community"
    confidence = doc["rules"][0]["fields"][0]["confidence"]
    confidence["evidence_ids"].append(approval)
    add("field calibration reviewed by Nexus", doc, True)
    confidence["verified_sessions"] = 0
    add("review reference alone is not a proof", doc, False)
    confidence["source"] = "upstream"
    add("offline field review is not Mod equivalence", doc, False)
    confidence.update(source="nexus", verified_sessions=1)
    doc["reports"].append(dict(doc["reports"][0], report_id=approval))
    add("an additional report named after a review is still a report", doc, False)

    # The source binding and the final consumer can share an observation,
    # but a Carrier SDK result is not a measurement of the Bridge reader.
    observed = deepcopy(original)
    observed["games"][0]["routes"] = ["bridge", "carrier"]
    report = observed["reports"][0]
    report.update(route="carrier", source="community")
    report["results"]["sr"]["status"] = "passed"
    rule = observed["rules"][0]
    rule["route"] = "bridge"
    engine = deepcopy(observed)
    engine["games"][0]["engine_version"] = "2022.3"
    engine["rules"][0].update(game_id=None, game_build=None, match={"engine_version": "2022.3"})
    add("a Carrier result cannot prove an engine source alone", engine, False)
    engine["rules"][0]["fields"][0]["confidence"]["evidence_ids"].append(approval)
    add("reviewed Bridge evidence for this engine release", engine, True)
    engine["games"][0]["engine_version"] = "2023.1"
    add("another engine release cannot supply this source calibration", engine, False)
    reading = rule["fields"][0]
    reading.update(field="layers", method="layer.picture", format=28, value="layer.picture", words=[3, 0])
    reading["confidence"].update(source="community", state="learning", score=0, verified_sessions=0)
    add("Carrier report with Bridge layer observation", observed, True)
    doc = deepcopy(observed)
    doc["reports"][0]["game_build"] = doc["rules"][0]["game_build"] = None
    add("Carrier and Bridge with no build restriction", doc, True)
    for case, source, final in (
            ("reversed roles", {"route": "carrier"}, {"route": "bridge"}),
            ("native report", {}, {"route": "native"}),
            ("engine-wide rule", {"game_id": None}, {}),
            ("different API", {}, {"api": "dx12"}),
            ("missing API", {}, {"api": None}),
            ("different build", {}, {"game_build": "2"}),
            ("missing source build", {"game_build": None}, {}),
            ("missing report build", {}, {"game_build": None})):
        doc = deepcopy(observed)
        doc["rules"][0].update(source)
        doc["reports"][0].update(final)
        add("invalid Bridge association: " + case, doc, False)
    doc = deepcopy(observed)
    doc["games"].append(dict(doc["games"][0], game_id="other", rule_ids=[]))
    doc["reports"][0]["game_id"] = "other"
    add("Carrier and Bridge belong to different known games", doc, False)
    report["source"] = "nexus"
    reading["confidence"].update(source="nexus", state="confirmed", score=95, verified_sessions=1)
    add("Carrier success alone cannot confirm a Bridge reading", observed, False)
    doc = deepcopy(observed)
    doc["reports"][0]["source"] = "community"
    doc["rules"][0]["fields"][0]["confidence"]["evidence_ids"].append(approval)
    add("reviewed Bridge producer sent with a Carrier report", doc, True)
    observed["reports"].append(dict(report, report_id="source-proof", route="bridge"))
    reading["confidence"]["evidence_ids"].append("source-proof")
    add("matching Bridge measurement alongside the Carrier report", observed, True)

    doc = deepcopy(original)
    doc["revocations"].append(dict(rule_id="velocity", revision=1, reason="withdrawn"))
    add("withdrawn", doc, False)
    doc["rules"][0].update(revision=2, history=[dict(revision=1, reason="revised")])
    add("new revision", doc, True)
    doc["revocations"].append(dict(doc["revocations"][0]))
    add("duplicate withdrawal", doc, False)
    doc = deepcopy(original)
    doc["notices"] = {name: "License\n\t https://example.invalid/\r\n" for name in
                      ("LICENSE", "THIRD_PARTY_NOTICES.md", "sources/luma-license.md")}
    add("distribution terms", doc, True)
    doc["notices"]["LICENSE"] = "\x01"
    add("notice non-printable control", doc, False)
    doc["notices"]["LICENSE"] = "许" * 90000
    add("notice UTF-8 byte limit", doc, False)
    doc["notices"]["LICENSE"] = "MIT"
    doc["notices"]["../replacement"] = "MIT"
    add("unknown notice name", doc, False)

    for index, (path, invalid) in enumerate([
            ("schema_version", 2), ("data_version", 0), ("data_version", 2**32),
            ("games.0.app_id", 42), ("games.0.executables", ["folder/file.exe"]),
            ("games.0.apis", ["dx11", "dx11"]), ("games.0.engine", "other"),
            ("games.0.settings", []), ("games.0.rule_ids", []), ("games.0.rule_ids", ["velocity", "absent"]),
            ("games.0.name.en", "a" * 2049), ("games.0.name.zh", "\u202e"),
            ("reports.0.date", "2025-02-29"), ("reports.0.report_id", "con.txt"),
            ("reports.0.source", "community"), ("reports.0.metrics", {"s": -0.25}),
            ("reports.0.game_id", "unknown"), ("reports.0.api", "vulkan"), ("reports.0.route", "carrier"),
            ("reports.0.game_build", "2"), ("reports.0.resolution.output", [0, 1]),
            ("reports.0.results.fg.status", "unverified"), ("reports.0.settings", {"machine_id": 42}),
            ("reports.0.notes", "https://example.invalid/"), ("reports.0.notes", "C:/player"),
            ("reports.0.notes", "/home/player/file"), ("reports.0.notes", "someone@example.invalid"),
            ("reports.0.notes", "USER_ID: value"), ("reports.0.notes", "76561190000000000"),
            ("reports.0.notes", "01020304-abcd-abcd-abcd-000000000000"),
            ("rules.0.layout", "0" * 16), ("rules.0.match", {"file_path": "private"}),
            ("rules.0.revision", 2), ("rules.0.sources.0.path", "sample/../code"),
            ("rules.0.fields.0.value", "非 ASCII"), ("rules.0.fields.0.words", [1] * 17),
            ("rules.0.fields.0.words", [-1]), ("rules.0.fields.0.format", 1.5),
            ("rules.0.fields.0.confidence.score", 94), ("rules.0.fields.0.confidence.contradictions", 1),
            ("rules.0.fields.0.confidence.source", "community"), ("rules.0.fields.0.confidence.source", "local"),
            ("rules.0.fields.0.confidence.last_verified_at", None), ("rules.0.fields.0.confidence.layout", "b" * 16),
            ("rules.0.fields.0.confidence.evidence_ids", ["unknown"])]):
        doc = deepcopy(original)
        parts = [int(x) if x.isdecimal() else x for x in path.split(".")]
        node = doc
        for part in parts[:-1]:
            node = node[part]
        node[parts[-1]] = invalid
        add(f"{index} invalid {path}", doc, False)

    for key in ("games", "rules", "reports"):
        doc = deepcopy(original)
        doc[key] += doc[key]
        add(f"duplicate {key}", doc, False)

    result = run([exe, "validate"], input=b"\n".join(rows) + b"\n", capture_output=True, timeout=20, check=True)
    for (description, version), output in zip(expected, result.stdout.splitlines(), strict=True):
        assert int(output) == version, (description, version, output)
    print(f"PASS {len(expected)} catalog checks through the production decoder and validator")


if __name__ == "__main__":
    main(*sys.argv[1:])
