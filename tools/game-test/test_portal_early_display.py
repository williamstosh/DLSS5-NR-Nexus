"""Synthetic Portal 2 DX9 deployments. Never launch Steam or inspect an active profile."""
import json
import os
from pathlib import Path
import unittest
from unittest.mock import patch

import bridge_deploy as deploy
import carrier_guard
import runner
import steam_game
import test_bridge_deploy as fixtures


@unittest.skipUnless(os.name == "nt", "Exclusive Windows deployment handles")
class PortalEarlyDisplay(unittest.TestCase):
    setUp = fixtures.Transaction.setUp
    transaction = fixtures.Transaction.transaction

    def portal(self, force=True):
        fixtures.Transaction.official_payload(self, "portal2")
        self.args.scene = "menu"
        self.proxy = self.exe.parent / "bin/d3d9.dll"
        self.renderer = [self.proxy.with_name(name) for name in ("engine.dll", "shaderapidx9.dll")]
        for path in self.renderer:
            fixtures.image(path, x86=True, dll=True)
        self.payload = self.root / "bridge-inputs.json"
        self.inputs = json.loads(self.payload.read_text())
        self.inputs.update(portalBinProxy=True, devControl=False,
                           displayRequest=dict(launch={}, NRFullscreenMode=int(force)))
        self.component = self.root / deploy.EARLY_DISPLAY
        self.config = self.root / "ReShade.ini"
        text = f"[NR-Nexus-Bridge]\nEnabled=1\n[RenoDX.DLSS5]\nNRFullscreenMode={int(force)}\n"
        if force:
            candidate = self.args.candidate_dir / "bridge"
            files = {}
            for key in (deploy.FRONTEND, deploy.CARRIER, deploy.EARLY_DISPLAY):
                name = Path(key).name
                for path in (candidate / name, self.root / key):
                    fixtures.image(path, x86=key != deploy.CARRIER, dll=key != deploy.CARRIER)
                files[name] = self.inputs["sha256"][key] = runner.sha(self.root / key)
            receipt = candidate / "bridge-build.json"
            runner.dump(receipt, dict(schema="nr-nexus-bridge-build/1", configuration="Release", devControl=False,
                                      commit="b" * 40, files=[dict(name=k, sha256=v) for k, v in files.items()]))
            self.inputs["wgl_component"] = dict(dll=deploy.EARLY_DISPLAY, relative=deploy.EARLY_DISPLAY,
                                                files=files, receiptSha256=runner.sha(receipt))
            text += "[ADDON]\nLoadFromDllMain=nexus-wgl32.dll\n"
        self.write_config(text)

    def write_config(self, text):
        self.config.write_text(text, encoding="ascii")
        self.inputs["sha256"][self.config.name] = runner.sha(self.config)
        runner.dump(self.payload, self.inputs)

    def test_native_dx9_loads_only_from_base_and_restores_after_failure(self):
        self.portal()
        self.assertEqual(deploy.preview(self.args, self.exe, self.context), self.source)
        self.assertEqual(deploy.source_components(self.root, "portal2"),
                         {self.component: "bridge/" + deploy.EARLY_DISPLAY})
        with self.assertRaisesRegex(RuntimeError, "synthetic interruption"), self.transaction():
            self.assertEqual(runner.sha(self.proxy), runner.sha(self.source))
            self.assertEqual(self.ini.read_text().splitlines(), ["[INSTALL]", "BasePath=" + str(self.root)])
            self.assertFalse(self.exe.with_name(deploy.EARLY_DISPLAY).exists())
            self.assertFalse(self.proxy.with_name(deploy.EARLY_DISPLAY).exists())
            with self.assertRaises(PermissionError):
                self.component.write_bytes(b"changed")
            raise RuntimeError("synthetic interruption")
        self.assertFalse(self.ini.exists() or self.proxy.exists())
        self.assertEqual(set(self.proxy.parent.iterdir()), set(self.renderer))
        self.assertEqual(json.loads((self.root / deploy.JOURNAL).read_text())["phase"], "restored")

    def test_guard_requires_early_component_engine_and_native_renderer_in_source(self):
        self.portal()
        cfg = dict(game="portal2", bridge_root=str(self.root), executable=str(self.exe), required_module=deploy.FRONTEND,
                   addon_sha256=runner.sha(self.root / deploy.FRONTEND), restorable_files=[])
        carrier_guard.configure(cfg, ["renodx-dlss5.addon64"], preview_host=self.source)
        with patch.object(steam_game, "portal_profile", return_value=None):
            steam_game.configure_portal(cfg, self.args, self.exe.parent)
        runtime = [self.component, *self.renderer]
        hashes = cfg["carrier"]["hashes"]
        self.assertEqual(cfg["carrier"]["source_runtime"], list(map(str, runtime)))
        self.assertTrue(carrier_guard.mapped_images(runtime, runtime, [], hashes, set()))
        self.assertIsNone(carrier_guard.mapped_images(self.renderer, runtime, [], hashes, set()))
        with self.assertRaisesRegex(RuntimeError, "path or hash"):
            carrier_guard.mapped_images([self.proxy.with_name(self.component.name), *self.renderer],
                                        runtime, [], hashes, set())
        self.component.write_bytes(b"changed")
        with self.assertRaisesRegex(RuntimeError, "path or hash"):
            carrier_guard.mapped_images(runtime, runtime, [], hashes, set())
        with self.assertRaisesRegex(ValueError, "DX9 source input"):
            deploy.preview(self.args, self.exe, self.context)

    def test_follow_preserves_old_build_without_early_component(self):
        self.portal(False)
        self.assertEqual(deploy.source_components(self.root, "portal2"), {})
        self.assertFalse(self.component.exists())
        self.assertEqual(deploy.preview(self.args, self.exe, self.context), self.source)
        self.write_config(self.config.read_text() + "[ADDON]\nLoadFromDllMain=nexus-wgl32.dll\n")
        with self.assertRaisesRegex(ValueError, "early display"):
            deploy.preview(self.args, self.exe, self.context)

    def test_reject_missing_registration_proxy_ambiguity_and_unpaired_build_before_deployment(self):
        self.portal()
        text = self.config.read_text()
        for invalid in (text.split("[ADDON]")[0], text + "[PROXY]\nProxyLibrary=nexus-wgl32.dll\n"):
            self.write_config(invalid)
            with self.assertRaisesRegex(ValueError, "early display"):
                deploy.preview(self.args, self.exe, self.context)
        self.write_config(text)
        local = self.proxy.with_name(self.component.name)
        fixtures.image(local, x86=True, dll=True)
        with self.assertRaisesRegex(FileExistsError, "existing game-local"):
            deploy.preview(self.args, self.exe, self.context)
        local.unlink()
        self.inputs["wgl_component"]["receiptSha256"] = "0" * 64
        runner.dump(self.payload, self.inputs)
        with self.assertRaisesRegex(ValueError, "build changed"):
            deploy.preview(self.args, self.exe, self.context)
        self.assertFalse(self.ini.exists() or self.proxy.exists())
