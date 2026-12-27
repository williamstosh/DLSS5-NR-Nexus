"""Offline regression for the native reference runner's capture receipts."""
import importlib.util
import json
from pathlib import Path
import sys
import time
import unittest
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory
import native_capture as native
import fg_quality_prepare as prep


def put(path, data):
    path.write_text(json.dumps(data), encoding="utf8")


class NativeCaptureTests(unittest.TestCase):
    def test_native_isolation_uses_current_controls_and_recognizes_legacy_seals(self):
        legacy = dict(NeuralUplift=0, NRIndependentFG=0, NRTemporalGuideEstimation=0)
        self.assertTrue(prep.native_source_only(legacy))
        self.assertTrue(prep.native_source_only(native.NATIVE_SETTINGS))
        self.assertNotIn("NRTemporalGuideEstimation", native.NATIVE_SETTINGS)
        for settings in (dict(NeuralUplift=0, NRIndependentFG=0),
                         legacy | dict(NRTemporalGuideEstimation=1),
                         legacy | dict(NRSceneFeed=1, NRUnifiedDLSSSR=0),
                         legacy | dict(NRSceneFeed=0),
                         native.NATIVE_SETTINGS | dict(NRUnifiedDLSSSR=1),
                         native.NATIVE_SETTINGS | dict(NeuralUplift=1),
                         native.NATIVE_SETTINGS | dict(NRIndependentFG=1)):
            with self.subTest(settings=settings):
                self.assertFalse(prep.native_source_only(settings))

    def test_capture_review_created_by_collector_for_fresh_runner_output(self):
        with project_temporary_directory() as temporary:
            run = native.runner.output_lifecycle.open_game_capture(native.ROOT, Path(temporary) / "run")
            review = run / native.runner.output_lifecycle.CAPTURE_REVIEW
            self.assertFalse(review.exists())
            # Stop at the first actual foreground check, before any input or sampler launch.
            with patch.object(native.desktop, "require_foreground", side_effect=RuntimeError("foreground check")):
                for step in ("slow", "fast"):
                    with self.assertRaisesRegex(RuntimeError, "foreground check"):
                        native.record(run, {}, step, Path("sampler.exe"), time.monotonic()+10)
                    self.assertEqual((review / step).resolve().parent, review)
                    self.assertTrue((review / step).is_dir())

    def sample(self):
        owner = dict(pid=7, hwnd=8, created=9, path="game.exe")
        size = native.WIDTH*native.HEIGHT*8
        rows = [dict(index=i,offset=i*size,bytes=size,format=10,bytes_per_pixel=8,
            row_bytes=native.WIDTH*8,roi_x=0,roi_y=0,roi_w=native.WIDTH,roi_h=native.HEIGHT,
            qpc_hz=10000000,start_qpc=100,deadline_qpc=1000,stop_qpc=700,
            last_present_qpc=110+10*i,acquire_qpc=111+10*i,copy_submit_qpc=112+10*i,
            accumulated=1,coalesced=0,masked_total=0) for i in range(13)]
        identity = "identity,7,8,9,0,1,1,12,10,3840,2160,0,0,3840,2160,10000000,100,1000,2537,12".split(",")
        status = "capture-status,10,13,0,0,700,readback_qpc,900"
        return rows,identity,status,owner,size*13

    def test_full_capture_identity_and_clock(self):
        self.assertEqual(native.check_capture_records(*self.sample())["format"],10)
        for key, value in (("roi_w",1920),("offset",5),("mask_total",1),("qpc_hz",10),("last_present_qpc",99)):
            rows,identity,status,owner,length = self.sample()
            rows[3]["masked_total" if key == "mask_total" else key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                native.check_capture_records(rows,identity,status,owner,length)
        rows,identity,status,owner,length = self.sample()
        identity[1] = "17"
        with self.assertRaises(ValueError):
            native.check_capture_records(rows,identity,status,owner,length)


    def test_target_config_and_sampler_receipt(self):
        with project_temporary_directory() as temporary:
            root = Path(temporary)
            ini = root/"ReShade.ini"
            sampler = root/"native-frame-sequence.exe"
            initial = (b"\xef\xbb\xbf[RenoDX.DLSS5]\r\nNeuralUplift=1\r\nNRIndependentFG=1\r\n"
                       b"NRTemporalGuideEstimation=1\r\nNRUnifiedDLSSSR=1\r\n"
                       b"OtherSetting=5\r\n[Other]\r\nNRIndependentFG=5\r\n")
            ini.write_bytes(initial)
            sampler.write_bytes(b"sample fixture")
            put(sampler.with_suffix(".json"), dict(source_sha256=native.digest(native.SOURCE),
                                                   exe_sha256=native.digest(sampler),cpu_check="passed"))
            cfg = dict(executable=str(root/"game.exe"),restorable_files=[str(ini)],
                       steam_scene="inside-wall-slot-2",capture_hold_seconds=125)
            native.prepare_target(cfg,"pq",sampler=sampler)
            self.assertEqual(ini.read_bytes(), initial)
            self.assertEqual(cfg["native_capture"]["schema"],native.SCHEMA)
            self.assertEqual(cfg["native_capture"]["max_frames"],37)
            from runner import protected_game_run
            out = root/"run"
            out.mkdir()
            with protected_game_run(cfg,out,[]):
                self.assertEqual(native.verify_ini(ini),cfg["native_capture"]["ini_staged_sha256"])
                self.assertIn(b"NRSceneFeed=0\r\n",ini.read_bytes())
                self.assertIn(b"NRUnifiedDLSSSR=0\r\n",ini.read_bytes())
                self.assertIn(b"NRTemporalGuideEstimation=1\r\n",ini.read_bytes())
                self.assertIn(b"OtherSetting=5\r\n",ini.read_bytes())
                self.assertIn(b"[Other]\r\nNRIndependentFG=5\r\n",ini.read_bytes())
                self.assertTrue(ini.read_bytes().startswith(b"\xef\xbb\xbf"))
            self.assertEqual(ini.read_bytes(), initial)
            # Actual guard also restores on a failure during the protected hold.
            failed = root/"failed"
            failed.mkdir()
            with self.assertRaisesRegex(RuntimeError,"capture failed"):
                with protected_game_run(cfg,failed,[]):
                    self.assertNotEqual(ini.read_bytes(), initial)
                    raise RuntimeError("capture failed")
            self.assertEqual(ini.read_bytes(), initial)
            sampler.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError,"sampler"):
                native.prepare_target(cfg,"pq",sampler=sampler)

    def test_public_terminal_capture(self):
        self.verify_terminal_capture(native.NATIVE_SETTINGS)

    def test_legacy_public_terminal_capture(self):
        settings = native.NATIVE_SETTINGS.copy()
        settings['NRTemporalGuideEstimation'] = settings.pop('NRSceneFeed')
        self.verify_terminal_capture(settings)

    def verify_terminal_capture(self, settings):
        with project_temporary_directory() as temporary:
            root=Path(temporary)
            run=root/"game"
            run.mkdir()
            owner=dict(pid=7,hwnd=8,created=9,path=str(run/"game.exe"))
            addon=str(run/"renodx-dlss5.addon64")
            policy=dict(schema=native.SCHEMA,source_only=True,settings=settings,
                        encoding="srgb",sampler_sha256="sampler",ini_before_sha256="original",ini_staged_sha256="staged",
                        ini=str(run/"ReShade.ini"),steps=["slow","fast"])
            target=dict(executable=owner["path"],required_module="renodx-dlss5.addon64",
                        addon_sha256="addon",native_capture=policy)
            rec=dict(owner=owner,source_only=True,name="slow",sampler_sha256="sampler")
            receipt=run/"slow-native.json"; put(receipt,rec)
            fast=run/"fast-native.json"; put(fast,dict(rec,name="fast"))
            put(run/"target.json",target)
            target_sha=prep.filehash(run/"target.json")
            guard=dict(verified=True,owned_process_exited=True,collectors_stopped=True)
            put(run/"guard-complete.json",guard)
            put(run/"source-manifest.json",dict(target_sha256=target_sha))
            put(run/"result.json",dict(result="passed",capture_hold="completed_by_signal",
                                       guard="verified_original_hashes_and_released"))
            put(run/"owned-process.json",owner)
            put(run/"capture-complete.json",dict(pid=7,completed=True))
            put(run/"native-settings.json",dict(settings=settings,path=policy["ini"],
                                                original_sha256="original",staged_sha256="staged"))
            acceptance=dict(schema=native.SCHEMA,owner=owner,native_source_only=True,settings=settings,
                            encoding="srgb",sampler_sha256="sampler",target_sha256=target_sha,
                            loaded={addon:"addon"},receipts={"slow":prep.filehash(receipt),"fast":prep.filehash(fast)},
                            staging_receipt_sha256=prep.filehash(run/"native-settings.json"))
            put(run/"acceptance.json",acceptance)
            plan,seal=prep.validate_capture(receipt,run,rec)
            self.assertTrue(plan["sdr"])
            self.assertEqual(seal,target_sha)
            etl=run/"vfg-display.etl";etl.write_bytes(b"fixture, not game evidence")
            cap=dict(owner,stopped=True,etl=str(etl),etl_sha256=prep.filehash(etl),
                     qpc_frequency=10000000,start_qpc=1,end_qpc=100)
            cap_path=run/"vfg-capture-receipt.json";put(cap_path,cap)
            reader=root/"native-reader.exe";reader.write_bytes(b"fixture")
            decoder_path=Path(__file__).with_name("decode-native-quality.py")
            spec=importlib.util.spec_from_file_location("native_decoder_fixture",decoder_path)
            decoder=importlib.util.module_from_spec(spec);spec.loader.exec_module(decoder)
            # No fake ETL success: verify direct runner receipts permit invocation.
            with patch.object(decoder.subprocess,"run",side_effect=RuntimeError("reader invoked")) as launch:
                with self.assertRaisesRegex(RuntimeError,"reader invoked"):
                    decoder.decode(SimpleNamespace(capture_receipt=cap_path,reader=reader,out=root/"decoded"))
                self.assertIn("--native-quality",launch.call_args.args[0])
            self.assertFalse((root/"verified.json").exists())
            for key,value in (("target_sha256","bad"),("receipts",{"slow":"bad"}),("loaded",{})):
                put(run/"acceptance.json",dict(acceptance,**{key:value}))
                with self.subTest(key=key),self.assertRaises(ValueError):
                    prep.validate_capture(receipt,run,rec)
            put(run/"acceptance.json",acceptance)
            put(run/"guard-complete.json",dict(guard,collectors_stopped=False))
            with self.assertRaisesRegex(ValueError,"terminal"):
                prep.validate_capture(receipt,run,rec)


if __name__ == "__main__":
    unittest.main()
