"""Mock-only desktop boundary tests; no game or window operations are issued."""
import ctypes as C
from ctypes import wintypes as W
from contextlib import ExitStack
import unittest
from unittest import mock

# Importing the adapter normally changes DPI awareness. Suppress all native calls
# at import too, so this suite never manipulates desktop state.
with mock.patch.object(C, 'WinDLL'):
    import desktop


class DesktopTests(unittest.TestCase):
    def setUp(self):
        self.window = dict(hwnd=123, pid=42, created=100, path=r'C:\game\game.exe')
        self.k = mock.Mock()
        self.u = mock.Mock()
        self.k.OpenProcess.return_value = 900
        self.k.WaitForSingleObject.return_value = 0x102
        self.k.GetProcessTimes.side_effect = self.times
        self.k.QueryFullProcessImageNameW.side_effect = self.path
        self.u.GetWindowThreadProcessId.side_effect = self.owner
        self.patchers = [mock.patch.object(desktop, 'k', self.k),
                         mock.patch.object(desktop, 'u', self.u)]
        for patcher in self.patchers:
            patcher.start()
            self.addCleanup(patcher.stop)

    def times(self, handle, created, exited, kernel, user):
        created._obj.dwLowDateTime = 100
        kernel._obj.dwLowDateTime = 10000000
        user._obj.dwLowDateTime = 20000000
        return True

    def path(self, handle, flags, buffer, size):
        buffer.value = self.window['path']
        return True

    def owner(self, hwnd, pid):
        if pid is not None:
            pid._obj.value = self.window['pid']
        return 7

    def test_retained_launcher_uses_one_handle_through_exit_and_closes_it(self):
        with ExitStack() as stack:
            lifetime = desktop.retain_process_lifetime(stack, 42, self.window['path'])
            self.assertEqual(lifetime(), (100, 0))

            def ended(handle, created, exited, kernel, user):
                exited._obj.dwLowDateTime = 111
                return self.times(handle, created, exited, kernel, user)

            self.k.GetProcessTimes.side_effect = ended
            self.assertEqual(lifetime(), (100, 111))
            self.k.OpenProcess.assert_called_once_with(desktop.QUERY_SYNC, False, 42)
            self.k.CloseHandle.assert_not_called()
        self.k.CloseHandle.assert_called_once_with(900)

    def test_launcher_mismatch_closes_handle_without_binding(self):
        with ExitStack() as stack:
            self.assertIsNone(desktop.retain_process_lifetime(stack, 42, 'other.exe'))
            self.k.CloseHandle.assert_called_once_with(900)
        self.k.CloseHandle.assert_called_once()

    def test_input_language_for_window_reads_owning_thread_layout(self):
        self.u.GetKeyboardLayout.return_value = 0x4090409
        self.assertEqual(desktop.input_language_for_window(self.window), 0x4090409)
        self.assertTrue(desktop.is_english_input_language(0x4090409))
        self.assertFalse(desktop.is_english_input_language(0x8040804))

    def test_english_input_preflight_sets_default_and_foreground_layout(self):
        self.u.GetForegroundWindow.return_value = self.window['hwnd']
        self.u.GetKeyboardLayout.side_effect = [0x8040804, 0x4090409]
        self.u.LoadKeyboardLayoutW.return_value = 0x4090409
        default = [0x8040804]

        def system_parameters(action, _param, value, _flags):
            if action == 0x0059:
                value._obj.value = default[0]
            elif action == 0x005A:
                default[0] = value._obj.value
            return True

        self.u.SystemParametersInfoW.side_effect = system_parameters
        self.u.PostMessageW.return_value = 1
        result = desktop.activate_english_input_language()
        self.assertEqual(result['default_before'], 0x8040804)
        self.assertEqual(result['default_after'], 0x4090409)
        self.assertEqual(result['foreground_after'], 0x4090409)
        self.u.SystemParametersInfoW.assert_any_call(0x005A, 0, mock.ANY, 0x0002)
        self.u.PostMessageW.assert_called_once_with(self.window['hwnd'], 0x0050, 0, 0x4090409)

    def test_metrics_live_and_single_handle_identity(self):
        self.assertEqual(desktop.process_metrics(42), dict(created=100, cpu_seconds=3))
        self.assertTrue(desktop.same_process(self.window))
        self.assertEqual(self.k.OpenProcess.call_count, 2)
        self.k.QueryFullProcessImageNameW.assert_called_once()
        self.assertEqual(self.k.CloseHandle.call_count, 2)

    def test_exited_handle_is_not_a_live_process(self):
        self.k.WaitForSingleObject.return_value = 0
        self.assertIsNone(desktop.process_metrics(42))
        self.assertFalse(desktop.same_process(self.window))
        self.k.GetProcessTimes.assert_not_called()

    def test_open_access_denied_is_unknown_not_a_successful_exit(self):
        self.k.OpenProcess.return_value = 0
        with mock.patch.object(C, 'get_last_error', return_value=5):
            with self.assertRaises(OSError):
                desktop.same_process(self.window)
            with self.assertRaises(OSError):
                desktop.process_metrics(42)
        with mock.patch.object(C, 'get_last_error', return_value=87):
            self.assertFalse(desktop.same_process(self.window))
            self.assertIsNone(desktop.process_metrics(42))

    def test_exit_during_metrics(self):
        self.k.WaitForSingleObject.side_effect = [0x102, 0]
        self.assertIsNone(desktop.process_metrics(42))

    def test_exit_time_rejects_stale_times(self):
        def exited(*args):
            self.times(*args)
            args[2]._obj.dwLowDateTime = 200
            return True
        self.k.GetProcessTimes.side_effect = exited
        self.assertIsNone(desktop.process_metrics(42))

    def test_pid_reuse_or_path_change_rejected(self):
        for field, value in [('created', 99), ('path', r'C:\other.exe')]:
            with self.subTest(field=field):
                identity = dict(self.window, **{field: value})
                self.assertFalse(desktop.same_process(identity))
                with self.assertRaisesRegex(RuntimeError, 'Refusing'):
                    desktop.terminate(identity)
        self.k.TerminateProcess.assert_not_called()

    def test_invalid_window_fails_activation_without_wait_or_post(self):
        self.u.IsWindow.return_value = False
        with mock.patch.object(desktop.time, 'sleep') as sleep:
            with self.assertRaisesRegex(RuntimeError, 'disappeared'):
                desktop.activate(self.window)
            desktop.close(self.window)
        sleep.assert_not_called()
        self.u.PostMessageW.assert_not_called()
        self.u.SetForegroundWindow.assert_not_called()

    def test_reused_hwnd_owner_does_not_close(self):
        def changed(hwnd, pid):
            pid._obj.value = 99
            return 7
        self.u.GetWindowThreadProcessId.side_effect = changed
        self.assertFalse(desktop.window_alive(self.window))
        desktop.close(self.window)
        self.u.PostMessageW.assert_not_called()

    def test_hwnd_owner_changes_during_identity_query(self):
        def changed(hwnd, pid):
            pid._obj.value = 42 if self.u.GetWindowThreadProcessId.call_count == 1 else 99
            return 7
        self.u.GetWindowThreadProcessId.side_effect = changed
        self.assertFalse(desktop.window_alive(self.window))

    def test_close_tolerates_only_invalid_hwnd_error(self):
        self.u.PostMessageW.return_value = False
        with mock.patch.object(C, 'get_last_error', return_value=1400):
            desktop.close(self.window)
        with mock.patch.object(C, 'get_last_error', return_value=5):
            with self.assertRaises(OSError):
                desktop.close(self.window)

    def test_close_live_window_posts_once(self):
        desktop.close(self.window)
        self.u.PostMessageW.assert_called_once_with(123, 0x10, 0, 0)

    def test_move_camera_sends_only_bounded_relative_movement(self):
        self.u.GetForegroundWindow.return_value = self.window['hwnd']
        movements = []
        def send(count, value, size):
            movement = value._obj
            movements.append((count, size, movement.type, movement.mi.dx, movement.mi.dy,
                              movement.mi.mouseData, movement.mi.dwFlags, movement.mi.time,
                              movement.mi.dwExtraInfo))
            return 1
        self.u.SendInput.side_effect = send
        with mock.patch.object(desktop, 'activate') as activate:
            for dx, dy in ((200, -200), (-200, 200), (0, 1), (1, 0)):
                desktop.move_camera(self.window, dx, dy)
        self.assertEqual(movements, [
            (1, C.sizeof(desktop.INPUT), 0, dx, dy, 0, 0x0001, 0, 0)
            for dx, dy in ((200, -200), (-200, 200), (0, 1), (1, 0))])
        self.assertEqual(self.k.OpenProcess.call_count, 4)
        activate.assert_not_called()
        self.u.SetForegroundWindow.assert_not_called()
        self.u.SetCursorPos.assert_not_called()

    def test_move_camera_rejects_invalid_deltas_before_native_checks(self):
        for value in (-201, 201, 2**64, 1.0, float('inf'), float('nan'), True, '1', None):
            for dx, dy in ((value, 0), (0, value)):
                with self.subTest(dx=dx, dy=dy), self.assertRaises(ValueError):
                    desktop.move_camera(self.window, dx, dy)
        self.k.OpenProcess.assert_not_called()
        self.u.IsWindow.assert_not_called()
        self.u.GetForegroundWindow.assert_not_called()
        self.u.SendInput.assert_not_called()

    def test_move_camera_rejects_lost_foreground_without_activation(self):
        self.u.GetForegroundWindow.return_value = 999
        with self.assertRaisesRegex(RuntimeError, 'not foreground'):
            desktop.move_camera(self.window, 10, -10)
        self.u.SendInput.assert_not_called()
        self.u.SetForegroundWindow.assert_not_called()

    def test_move_camera_rejects_dead_window_or_replaced_process(self):
        self.u.GetForegroundWindow.return_value = self.window['hwnd']
        self.u.IsWindow.return_value = False
        with self.assertRaisesRegex(RuntimeError, 'identity changed'):
            desktop.move_camera(self.window, 10, 0)
        self.u.IsWindow.return_value = True
        with self.assertRaisesRegex(RuntimeError, 'identity changed'):
            desktop.move_camera(dict(self.window, created=99), 10, 0)
        self.u.GetWindowThreadProcessId.side_effect = lambda hwnd, pid: (
            setattr(pid._obj, 'value', 99) or 7)
        with self.assertRaisesRegex(RuntimeError, 'identity changed'):
            desktop.move_camera(self.window, 10, 0)
        self.u.SendInput.assert_not_called()

    def test_move_camera_checks_foreground_after_process_identity(self):
        self.u.GetForegroundWindow.return_value = self.window['hwnd']
        def lose_focus(*args):
            self.u.GetForegroundWindow.return_value = 999
            return self.path(*args)
        self.k.QueryFullProcessImageNameW.side_effect = lose_focus
        with self.assertRaisesRegex(RuntimeError, 'not foreground'):
            desktop.move_camera(self.window, 10, 0)
        self.u.SendInput.assert_not_called()

    def test_move_camera_reports_sendinput_failure_without_retry(self):
        self.u.GetForegroundWindow.return_value = self.window['hwnd']
        self.u.SendInput.return_value = 0
        with self.assertRaisesRegex(RuntimeError, 'Camera movement failed'):
            desktop.move_camera(self.window, 10, -10)
        self.u.SendInput.assert_called_once()

    def test_park_cursor_moves_inside_window_without_mouse_buttons(self):
        def rect(hwnd, value):
            value._obj.right, value._obj.bottom = 3840, 2160
            return True

        def origin(hwnd, point):
            point._obj.x -= 3840
            point._obj.y += 40
            return True

        self.u.GetClientRect.side_effect = rect
        self.u.ClientToScreen.side_effect = origin
        self.u.GetSystemMetrics.side_effect = {76: -3840, 77: 40, 78: 7680, 79: 2160}.__getitem__
        movements = []
        self.u.SendInput.side_effect = lambda count, value, size: movements.append(
            (value._obj.type, value._obj.mi.dx, value._obj.mi.dy, value._obj.mi.dwFlags)) or 1
        with mock.patch.object(desktop, 'ensure_foreground') as activate, \
                mock.patch.object(desktop.time, 'sleep') as sleep:
            desktop.park_cursor(self.window)
            desktop.park_cursor(self.window, client_point=(220, 1020))
        self.assertEqual(activate.call_args_list, [mock.call(self.window)] * 2)
        self.u.SetCursorPos.assert_not_called()
        self.assertEqual(movements, [(0, 32763, 65535, 0xC001), (0, 1878, 30961, 0xC001)])
        self.assertEqual(sleep.call_args_list, [mock.call(.12)] * 2)

    def test_park_cursor_movement_rejection_does_not_wait_for_frame(self):
        self.u.GetClientRect.side_effect = lambda hwnd, rect: (
            setattr(rect._obj, 'right', 3840), setattr(rect._obj, 'bottom', 2160))
        self.u.GetSystemMetrics.side_effect = {76: 0, 77: 0, 78: 3840, 79: 2160}.__getitem__
        self.u.SendInput.return_value = 0
        with mock.patch.object(desktop, 'ensure_foreground'), mock.patch.object(desktop.time, 'sleep') as sleep:
            with self.assertRaisesRegex(RuntimeError, 'Cursor movement failed'):
                desktop.park_cursor(self.window)
        sleep.assert_not_called()
        self.u.SetCursorPos.assert_not_called()

    def test_park_cursor_rejects_unconfirmed_window_without_moving(self):
        with mock.patch.object(desktop, 'ensure_foreground', side_effect=RuntimeError('unconfirmed')):
            with self.assertRaisesRegex(RuntimeError, 'unconfirmed'):
                desktop.park_cursor(self.window)
        self.u.SetCursorPos.assert_not_called()
        self.u.SendInput.assert_not_called()

    def test_park_cursor_rejects_empty_window_without_moving(self):
        with mock.patch.object(desktop, 'ensure_foreground'):
            with self.assertRaisesRegex(ValueError, 'Empty client area'):
                desktop.park_cursor(self.window)
        self.u.SetCursorPos.assert_not_called()
        self.u.SendInput.assert_not_called()

    def test_click_spans_a_render_poll_and_always_releases(self):
        self.u.GetClientRect.side_effect = lambda hwnd, rect: (
            setattr(rect._obj, 'right', 3840), setattr(rect._obj, 'bottom', 2160))
        self.u.SetCursorPos.return_value = True
        self.u.SendInput.return_value = 1
        order = []
        self.u.SendInput.side_effect = lambda count, value, size: order.append(value._obj.mi.dwFlags) or 1
        with mock.patch.object(desktop, 'ensure_foreground'), \
                mock.patch.object(desktop.time, 'sleep', side_effect=lambda seconds: order.append(seconds)):
            desktop.click(self.window, 100, 100)
        self.assertEqual(order[0], 2)
        self.assertGreaterEqual(order[1], .1)
        self.assertEqual(order[2], 4)

        order.clear()
        with mock.patch.object(desktop, 'ensure_foreground'), \
                mock.patch.object(desktop.time, 'sleep', side_effect=RuntimeError('interrupted')):
            with self.assertRaisesRegex(RuntimeError, 'interrupted'):
                desktop.click(self.window, 100, 100)
        self.assertEqual(order, [2, 4])

    def test_f6_capture_hotkey_holds_its_scan_and_releases_after_interruption(self):
        for interrupted in (False, True):
            with self.subTest(interrupted=interrupted):
                events = []
                self.u.GetForegroundWindow.return_value = self.window['hwnd']

                def send(count, event, size):
                    events.append(('scan', event._obj.ki.wScan, event._obj.ki.dwFlags))
                    return 1

                def hold(seconds):
                    events.append(('hold', seconds))
                    if interrupted:
                        raise RuntimeError('hold interrupted')

                self.u.SendInput.side_effect = send
                with mock.patch.object(desktop.time, 'sleep', side_effect=hold):
                    if interrupted:
                        with self.assertRaisesRegex(RuntimeError, 'hold interrupted'):
                            desktop.key(self.window, 'F6', activate=False)
                    else:
                        desktop.key(self.window, 'F6', activate=False)
                self.assertEqual(events, [('scan', 0x40, 8), ('hold', .2), ('scan', 0x40, 10)])

    def test_default_menu_key_spans_render_polls(self):
        order = []
        self.u.SendInput.side_effect = lambda count, value, size: order.append(value._obj.ki.dwFlags) or 1
        with mock.patch.object(desktop, 'ensure_foreground'), \
                mock.patch.object(desktop.time, 'sleep', side_effect=lambda seconds: order.append(seconds)):
            desktop.key(self.window, 'ENTER')
        self.assertEqual(order, [8, .2, 10])

    def test_shift_uses_left_shift_scan_code(self):
        order = []
        self.u.SendInput.side_effect = lambda count, value, size: order.append(
            (value._obj.ki.wVk, value._obj.ki.wScan, value._obj.ki.dwFlags)) or 1
        with mock.patch.object(desktop, 'ensure_foreground'), \
                mock.patch.object(desktop.time, 'sleep', side_effect=lambda seconds: order.append(seconds)):
            desktop.key(self.window, 'SHIFT')
        self.assertEqual(order, [(0, 0x2A, 8), .2, (0, 0x2A, 10)])

    def test_full_keyboard_categories_emit_distinct_physical_keys(self):
        self.assertTrue(set('ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789') <= desktop.KEYS.keys())
        self.assertTrue({f'F{n}' for n in range(1, 25)} <= desktop.KEYS.keys())
        cases = [('home', 0x47, 9), ('KP_7', 0x47, 8), ('End', 0x4F, 9),
                 ('ins', 0x52, 9), ('DELETE', 0x53, 9), ('pgup', 0x49, 9), ('pgdn', 0x51, 9),
                 ('Return', 0x1C, 8), ('KP_ENTER', 0x1C, 9),
                 ('RightCtrl', 0x1D, 9), ('ctrl', 0x1D, 8), ('altgr', 0x38, 9), ('ALT', 0x38, 8),
                 ('RSHIFT', 0x36, 8), ('LSHIFT', 0x2A, 8), ('RWIN', 0x5C, 9), ('MENU', 0x5D, 9),
                 ('/', 0x35, 8), ('KP_DIVIDE', 0x35, 9), ('KP_MULTIPLY', 0x37, 8),
                 ('PrtSc', 0x37, 9), ('KP_ADD', 0x4E, 8), ('KP_SUBTRACT', 0x4A, 8),
                 ('KP_DECIMAL', 0x53, 8), ('NUMPAD0', 0x52, 8), ('\\', 0x2B, 8), ('`', 0x29, 8),
                 ('ISO_BACKSLASH', 0x56, 8), ('NUMLOCK', 0x45, 8), ('SCROLLLOCK', 0x46, 8),
                 ('CAPSLOCK', 0x3A, 8), ('F12', 0x58, 8), ('F13', 0x64, 8), ('F24', 0x76, 8)]
        for name, scan, flags in cases:
            with self.subTest(key=name):
                events = []
                self.u.SendInput.side_effect = lambda count, event, size: events.append(
                    (count, event._obj.ki.wVk, event._obj.ki.wScan, event._obj.ki.dwFlags)) or 1
                with mock.patch.object(desktop, 'ensure_foreground') as foreground, mock.patch.object(
                        desktop.time, 'sleep', side_effect=lambda seconds: events.append(seconds)):
                    desktop.key(self.window, name)
                foreground.assert_called_once_with(self.window)
                self.assertEqual(events, [(1, 0, scan, flags), .2, (1, 0, scan, flags | 2)])

    def test_key_rejects_special_sequences_and_invalid_values_before_activation(self):
        with mock.patch.object(desktop, 'ensure_foreground') as foreground:
            for name, seconds in [('Pause', .2), ('Break', .2), ('FN', .2), ('MEDIA_UNKNOWN', .2),
                                  ('Ctrl+F6', .2), (None, .2), ('HOME', 0), ('HOME', 2.01),
                                  ('HOME', float('nan')), ('HOME', True), ('HOME', '.2')]:
                with self.subTest(key=name, seconds=seconds), self.assertRaises(ValueError):
                    desktop.key(self.window, name, seconds)
        foreground.assert_not_called()
        self.u.SendInput.assert_not_called()

    def test_extended_home_release_survives_hold_failure(self):
        events = []
        self.u.SendInput.side_effect = lambda count, event, size: events.append(
            (event._obj.ki.wScan, event._obj.ki.dwFlags)) or 1
        with mock.patch.object(desktop, 'ensure_foreground'), mock.patch.object(
                desktop.time, 'sleep', side_effect=RuntimeError('interrupted')):
            with self.assertRaisesRegex(RuntimeError, 'interrupted'):
                desktop.key(self.window, 'HOME')
        self.assertEqual(events, [(0x47, 9), (0x47, 11)])

    def test_failed_key_down_still_releases_and_failed_release_is_reported(self):
        with mock.patch.object(desktop, 'ensure_foreground'), mock.patch.object(
                desktop.time, 'sleep') as hold, mock.patch.object(C, 'get_last_error', return_value=5):
            self.u.SendInput.side_effect = [0, 1]
            with self.assertRaises(OSError):
                desktop.key(self.window, 'HOME')
            hold.assert_not_called()
            self.assertEqual(self.u.SendInput.call_count, 2)
            self.u.SendInput.reset_mock()
            self.u.SendInput.side_effect = [1, 0]
            with self.assertRaisesRegex(RuntimeError, 'Key release failed'):
                desktop.key(self.window, 'HOME')
            self.assertEqual(self.u.SendInput.call_count, 2)

    def test_reused_pid_with_same_hwnd_does_not_close(self):
        with mock.patch.object(desktop, '_metrics', return_value=dict(created=101)):
            desktop.close(self.window)
        self.u.PostMessageW.assert_not_called()

    def test_activate_detects_disappearance_on_retry(self):
        with mock.patch.object(desktop, 'window_alive', side_effect=[True, False]), \
                mock.patch.object(desktop.time, 'sleep'):
            self.u.GetForegroundWindow.return_value = 456
            with self.assertRaisesRegex(RuntimeError, 'disappeared'):
                desktop.activate(self.window)
        self.u.SetForegroundWindow.assert_called_once()

    def test_foreground_permission_is_reported_without_masking_denial(self):
        self.u.GetForegroundWindow.return_value = 456
        with mock.patch.object(desktop.os, 'getpid', return_value=7):
            expected = dict(granted=True, error=None, caller_pid=7, foreground_hwnd=456,
                foreground_pid=42, foreground_thread=7, requested_pid=77)
            self.u.AllowSetForegroundWindow.return_value = True
            self.assertEqual(desktop.grant_foreground_permission(77), expected)
            self.u.AllowSetForegroundWindow.assert_called_once_with(77)
            self.u.AllowSetForegroundWindow.return_value = False
            with mock.patch.object(C, 'get_last_error', return_value=5):
                expected.update(granted=False, error=5, requested_pid=88)
                self.assertEqual(desktop.grant_foreground_permission(88), expected)

    def test_automatic_activation_restores_minimized_target_and_detaches_threads(self):
        self.u.GetForegroundWindow.side_effect = [999, 123, 123]
        self.u.IsIconic.return_value = True
        self.k.GetCurrentThreadId.return_value = 8
        self.u.AttachThreadInput.return_value = True
        receipt = desktop.ensure_foreground(self.window)
        self.assertEqual((receipt['hwnd'], receipt['pid'], receipt['created']), (123, 42, 100))
        self.u.ShowWindow.assert_called_once_with(123, 9)
        self.u.SetForegroundWindow.assert_called_once_with(123)
        self.assertEqual(self.u.AttachThreadInput.call_args_list, [mock.call(8, 7, True), mock.call(8, 7, False)])
        self.u.SendInput.assert_not_called()

    def test_foreground_already_correct_does_not_wait_or_activate_again(self):
        self.u.GetForegroundWindow.return_value = 123
        with mock.patch.object(desktop.time, 'sleep') as sleep:
            desktop.ensure_foreground(self.window)
        self.u.SetForegroundWindow.assert_not_called()
        sleep.assert_not_called()

    def test_automatic_activation_denial_has_bounded_deadline(self):
        self.u.GetForegroundWindow.return_value = 999
        with mock.patch.object(desktop.time, 'monotonic', side_effect=[0, 0, 8, 8]), \
                mock.patch.object(desktop.time, 'sleep'):
            with self.assertRaisesRegex(desktop.ForegroundActivationDenied, 'no input sent'):
                desktop.activate(self.window)
        self.u.SendInput.assert_not_called()

    def test_automatic_activation_rechecks_identity_and_focus_before_input(self):
        with mock.patch.object(desktop, 'activate'), \
                mock.patch.object(desktop, 'window_alive', return_value=False):
            with self.assertRaisesRegex(desktop.ForegroundActivationDenied, 'identity'):
                desktop.key(self.window, 'SPACE')
        self.u.SendInput.assert_not_called()

    def test_capture_hold_key_refuses_lost_focus_without_reactivating(self):
        self.u.GetForegroundWindow.return_value = 456
        with mock.patch.object(desktop, 'window_alive', return_value=True), mock.patch.object(
                desktop, 'ensure_foreground') as activate:
            with self.assertRaisesRegex(RuntimeError, 'not foreground'):
                desktop.key(self.window, 'F6', activate=False)
        activate.assert_not_called()
        self.u.SendInput.assert_not_called()

    def test_terminate_waits_on_same_verified_handle(self):
        self.k.WaitForSingleObject.side_effect = [0x102, 0x102, 0x102, 0]
        desktop.terminate(self.window, timeout=.25)
        self.k.OpenProcess.assert_called_once_with(desktop.QUERY_SYNC | 1, False, 42)
        self.k.TerminateProcess.assert_called_once_with(900, 1)
        self.k.WaitForSingleObject.assert_called_with(900, 250)
        self.k.CloseHandle.assert_called_once_with(900)

    def test_terminate_timeout_is_reported(self):
        with self.assertRaises(TimeoutError):
            desktop.terminate(self.window, timeout=0)
        self.k.CloseHandle.assert_called_once_with(900)

    def test_exit_racing_terminate_failure_is_tolerated(self):
        self.k.WaitForSingleObject.side_effect = [0x102, 0x102, 0x102, 0, 0]
        self.k.TerminateProcess.return_value = False
        desktop.terminate(self.window)

    def test_live_terminate_failure_propagates(self):
        self.k.TerminateProcess.return_value = False
        with mock.patch.object(C, 'get_last_error', return_value=5):
            with self.assertRaises(OSError):
                desktop.terminate(self.window)
        self.k.CloseHandle.assert_called_once_with(900)

    def test_terminate_already_exited_never_kills(self):
        self.k.WaitForSingleObject.return_value = 0
        with self.assertRaisesRegex(RuntimeError, 'Refusing'):
            desktop.terminate(self.window)
        self.k.TerminateProcess.assert_not_called()
        self.k.CloseHandle.assert_called_once_with(900)

    def test_wait_exit_timeout_and_reused_pid(self):
        self.assertFalse(desktop.wait_exit(self.window, timeout=0))
        self.assertTrue(desktop.wait_exit(dict(self.window, created=99)))

    def test_wait_exit_missing_pid_and_access_denied(self):
        self.k.OpenProcess.return_value = None
        with mock.patch.object(C, 'get_last_error', return_value=87):
            self.assertTrue(desktop.wait_exit(self.window))
        with mock.patch.object(C, 'get_last_error', return_value=5):
            with self.assertRaises(OSError):
                desktop.wait_exit(self.window)

    def test_query_failure_does_not_claim_exit(self):
        self.k.QueryFullProcessImageNameW.return_value = False
        self.k.QueryFullProcessImageNameW.side_effect = None
        with mock.patch.object(C, 'get_last_error', return_value=5):
            with self.assertRaises(OSError):
                desktop.wait_exit(self.window)

    def test_wait_failure_and_timeout_validation(self):
        self.k.WaitForSingleObject.return_value = 0xffffffff
        with self.assertRaises(OSError):
            desktop.process_metrics(42)
        for value in (-1, float('inf'), float('nan'), 3601):
            with self.subTest(value=value), self.assertRaises(ValueError):
                desktop.terminate(self.window, timeout=value)

    def test_modules_read_only_paths_and_resize(self):
        psapi = mock.Mock()
        def enum(handle, handles, size, needed, flags):
            needed._obj.value = 300 * C.sizeof(W.HMODULE)
            if len(handles) >= 300:
                for i in range(300):
                    handles[i] = i + 1
            return True
        def name(handle, module, buffer, size):
            buffer.value = r'C:\game\addon.dll'
            return len(buffer.value)
        psapi.EnumProcessModulesEx.side_effect = enum
        psapi.GetModuleFileNameExW.side_effect = name
        with mock.patch.object(C, 'WinDLL', return_value=psapi):
            paths = desktop.modules(self.window)
        self.assertEqual(paths, [r'C:\game\addon.dll'] * 300)
        self.assertEqual(psapi.EnumProcessModulesEx.call_count, 2)
        self.k.OpenProcess.assert_called_once_with(desktop.QUERY_SYNC | 0x400 | 0x10, False, 42)
        self.k.TerminateProcess.assert_not_called()
        self.k.CloseHandle.assert_called_once_with(900)

    def test_modules_rejects_identity_change(self):
        with self.assertRaisesRegex(RuntimeError, 'identity changed'):
            desktop.modules(dict(self.window, created=99))
        self.k.CloseHandle.assert_called_once_with(900)

    def test_modules_errors_and_mid_enumeration_exit(self):
        psapi = mock.Mock()
        def enum(handle, handles, size, needed, flags):
            needed._obj.value = 0
            return True
        psapi.EnumProcessModulesEx.side_effect = enum
        with mock.patch.object(C, 'WinDLL', return_value=psapi), \
                mock.patch.object(desktop, '_same_handle', side_effect=[True, False]):
            with self.assertRaisesRegex(RuntimeError, 'exited during'):
                desktop.modules(self.window)
        psapi.EnumProcessModulesEx.side_effect = None
        psapi.EnumProcessModulesEx.return_value = False
        with mock.patch.object(C, 'WinDLL', return_value=psapi):
            with self.assertRaises(OSError):
                desktop.modules(self.window)

    def test_module_path_failure_and_truncation_release_handle(self):
        psapi = mock.Mock()
        def enum(handle, handles, size, needed, flags):
            handles[0] = 1
            needed._obj.value = C.sizeof(W.HMODULE)
            return True
        psapi.EnumProcessModulesEx.side_effect = enum
        for length, exception in [(0, OSError), (32768, RuntimeError)]:
            with self.subTest(length=length), mock.patch.object(C, 'WinDLL', return_value=psapi):
                psapi.GetModuleFileNameExW.return_value = length
                self.k.CloseHandle.reset_mock()
                with self.assertRaises(exception):
                    desktop.modules(self.window)
                self.k.CloseHandle.assert_called_once_with(900)


if __name__ == '__main__':
    unittest.main()
