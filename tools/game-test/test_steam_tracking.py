from pathlib import Path
import sys
import unittest

import steam_tracking

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory


class SteamTrackingTests(unittest.TestCase):
    def test_fresh_appid_pid_required_argument_and_complete_line(self):
        with project_temporary_directory() as temporary:
            root = Path(temporary)
            (root / "logs").mkdir()
            logfile = root / "logs/gameprocess_log.txt"
            valid = b"AppID 1611430 adding PID 938 as a tracked process TBC.exe -DX12\n"
            logfile.write_bytes(valid)  # A matching but stale entry must not establish ownership.
            proof = steam_tracking.log_start(root / "Steam.exe")
            self.assertIsNone(steam_tracking.new_tracking_record(proof, "1611430", 938, "-dx12"))
            with logfile.open("ab") as stream:
                stream.write(valid.replace(b"1611430", b"22222"))
                stream.write(valid.replace(b"938", b"1200"))
                stream.write(valid.replace(b"DX12", b"DX12off"))
                stream.write(valid.rstrip(b"\n"))
            self.assertIsNone(steam_tracking.new_tracking_record(proof, "1611430", 938, "-dx12"))
            with logfile.open("ab") as stream:
                stream.write(b"\n")
            self.assertEqual(steam_tracking.new_tracking_record(proof, "1611430", 938, "-dx12"),
                             valid.decode("ascii").strip())

    def test_truncated_log_cannot_provide_fresh_ownership(self):
        with project_temporary_directory() as temporary:
            root = Path(temporary)
            (root / "logs").mkdir()
            logfile = root / "logs/gameprocess_log.txt"
            logfile.write_bytes(b"before request")
            proof = steam_tracking.log_start(root / "Steam.exe")
            logfile.write_bytes(b"rotated")
            with self.assertRaisesRegex(RuntimeError, "rotated"):
                steam_tracking.new_tracking_record(proof, "1611430", 938, "-dx12")


if __name__ == "__main__":
    unittest.main()
