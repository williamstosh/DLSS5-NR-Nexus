from contextlib import ExitStack
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

import bg3_steam as bg

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory

STEAM = Path(r"D:\TestSteam\steam.exe")
LAUNCHER = Path(r"F:\Fixture\Baldurs Gate 3\Launcher\LariLauncher.exe")
VULKAN = Path(r"F:\Fixture\Baldurs Gate 3\bin\bg3.exe")


def stamped(*messages):
    return "\n".join("[2026-12-08 13:56:51] " + line for line in messages)


CONSOLE = stamped(
    f'ExecCommandLine: "{STEAM} -applaunch 1086940"',
    'GameAction [AppID 1086940, ActionID 99] : LaunchApp changed task to CreatingProcess with ""',
    'GameAction [AppID 1086940, ActionID 99] : LaunchApp continues with user response "CreatingProcess"',
    f'Game process added : AppID 1086940 ""{LAUNCHER}" --skip-launcher", ProcID 49, IP 0.0.0.0:0',
    'GameAction [AppID 1086940, ActionID 99] : LaunchApp changed task to Completed with ""',
    f'Game process updated : AppID 1086940 ""{LAUNCHER}" --skip-launcher", ProcID 14, IP 0.0.0.0:0')
PROCESS = stamped(r'AppID 1086940 adding PID 14 as a tracked process ""..\bin\bg3.exe" --skip-launcher -externalcrashhandler parent"')


class SteamBg3ReceiptTests(unittest.TestCase):
    def test_exact_command_then_one_action_then_actual_matching_leaf(self):
        self.assertEqual(bg.read_receipt(CONSOLE, PROCESS, STEAM, LAUNCHER),
                         dict(steam_action=99, launcher_pid=49, leaf_pid=14))
        self.assertIsNone(bg.read_receipt(CONSOLE, PROCESS.replace("14", "15"), STEAM, LAUNCHER))
        self.assertIsNone(bg.read_receipt(CONSOLE, PROCESS.replace("bg3.exe", "bg3_dx11.exe"), STEAM, LAUNCHER))
        self.assertIsNone(bg.read_receipt(CONSOLE.replace("CreatingProcess", "LaunchConfirmation"), PROCESS, STEAM, LAUNCHER))
        self.assertIsNone(bg.read_receipt(CONSOLE.replace(" -applaunch 1086940", " -applaunch 1086940 -vulkan"),
                                          PROCESS, STEAM, LAUNCHER))
        more = stamped('GameAction [AppID 1086940, ActionID 101] : LaunchApp changed task to CreatingProcess with ""')
        self.assertIsNone(bg.read_receipt(CONSOLE + "\n" + more, PROCESS, STEAM, LAUNCHER))

    def test_one_time_skip_launcher_requires_the_exact_recorded_flag(self):
        explicit = CONSOLE.replace(" -applaunch 1086940", " -applaunch 1086940 --skip-launcher", 1)
        self.assertEqual(bg.read_receipt(explicit, PROCESS, STEAM, LAUNCHER,
                                        launch_args=["--skip-launcher"]),
                         dict(steam_action=99, launcher_pid=49, leaf_pid=14))
        self.assertIsNone(bg.read_receipt(explicit, PROCESS, STEAM, LAUNCHER))
        self.assertIsNone(bg.read_receipt(CONSOLE, PROCESS, STEAM, LAUNCHER,
                                          launch_args=["--skip-launcher"]))
        self.assertIsNone(bg.read_receipt(explicit.replace("--skip-launcher", "-vulkan", 1),
                                          PROCESS, STEAM, LAUNCHER, launch_args=["--skip-launcher"]))

    def test_win32_native_parentage_is_independent_of_the_steam_text(self):
        cfg = {"steam": str(STEAM), "executable": str(VULKAN), "bg3_launcher": str(LAUNCHER)}
        start = {"after": 100, "bg3_broker": {name: name for name in bg.LOGS}}
        leaf = dict(ProcessId=14, ExecutablePath=str(VULKAN), ParentProcessId=49)
        env = {14: (leaf, {"created": 104})}
        times = [101, 0]
        with (
            patch.object(bg, "log_delta", side_effect=lambda value: CONSOLE if value==bg.LOGS[0] else PROCESS),
            patch.object(bg.runner, "steam_launch_parent", side_effect=lambda pid: env.get(pid,(None, None))),
            patch.object(bg.desktop, "same_process", return_value=True) as check,
            patch.object(bg.desktop, "retain_process_lifetime", return_value=lambda: times) as retain,
            ExitStack() as handles,
        ):
            binding = bg.LauncherBinding(handles)
            # The launcher may be gone by the time Steam logs the leaf or CIM returns.
            self.assertIsNone(bg.read_receipt(CONSOLE.split("Completed")[0], "", STEAM, LAUNCHER, binding))
            retain.assert_called_once_with(handles, 49, LAUNCHER)
            result = bg.find_owned(cfg, start, binding)
            self.assertEqual((result["pid"], result["launcher_pid"], result["steam_action"]), (14,49,99))
            self.assertTrue(result["termination_authorized"])
            times[1] = 105
            self.assertEqual(result, bg.find_owned(cfg, start, binding))
            retain.assert_called_once()
            check.return_value = False
            self.assertIsNone(bg.find_owned(cfg, start, binding))
            check.return_value = True
            leaf["ParentProcessId"] = 50
            self.assertIsNone(bg.find_owned(cfg, start, binding))
            leaf["ParentProcessId"] = 49
            for lifetime in ([99, 105], [101, 103], [104, 0]):
                times[:] = lifetime
                self.assertIsNone(bg.find_owned(cfg, start, binding))
            times[:] = [101, 105]
            binding.pid = 51
            self.assertIsNone(bg.find_owned(cfg, start, binding))
            retain.return_value = None
            self.assertIsNone(bg.find_owned(cfg, start, bg.LauncherBinding(handles)))

    def test_log_checks_identity_and_discards_partial_last_line(self):
        with project_temporary_directory() as temporary:
            root = Path(temporary) / "logs"
            root.mkdir()
            for name in bg.LOGS:
                (root / name).write_bytes(b"old\n")
            mark = bg.log_start(root.parent / "steam.exe")[bg.LOGS[0]]
            with (root / bg.LOGS[0]).open("ab") as output:
                output.write(b"new\npartial")
            self.assertEqual(bg.log_delta(mark), "new\n")
            (root / bg.LOGS[0]).write_bytes(b"x")
            with self.assertRaisesRegex(RuntimeError, "rotated"):
                bg.log_delta(mark)


if __name__ == "__main__":
    unittest.main()
