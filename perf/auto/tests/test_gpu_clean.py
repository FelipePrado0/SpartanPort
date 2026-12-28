import datetime
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from gpu_clean import steam_intervals  # noqa: E402

LOG = """[2026-11-23 10:38:20] AppID 252950 adding PID 42880 as a tracked process
[2026-11-23 10:38:21] AppID 252950 adding PID 33116 as a tracked process
[2026-11-23 11:36:56] AppID 252950 no longer tracking PID 42880, exit code 0
[2026-11-23 11:36:56] AppID 252950 no longer tracking PID 33116, exit code 0
[2026-11-22 08:00:00] AppID 9 adding PID 5 as a tracked process
[2026-11-23 12:00:00] AppID 7 adding PID 1 as a tracked process
"""
NOW = datetime.datetime(2026, 11, 23, 13, 0)


class SteamIntervalsTest(unittest.TestCase):
    def test_game_ends_with_its_last_process(self):
        intervals = steam_intervals(LOG, NOW)
        self.assertEqual(intervals[0], ("252950", datetime.datetime(2026, 11, 23, 10, 38, 20),
                                        datetime.datetime(2026, 11, 23, 11, 36, 56)))

    def test_running_game_lasts_until_now(self):
        self.assertIn(("7", datetime.datetime(2026, 11, 23, 12, 0), NOW), steam_intervals(LOG, NOW))

    def test_old_open_entry_is_a_leftover(self):
        self.assertNotIn("9", [app for app, _, _ in steam_intervals(LOG, NOW)])

    def test_remove_line_ends_a_game(self):
        log = "[2026-11-23 10:00:00] AppID 1 adding PID 2 as a tracked process\n" \
              "[2026-11-23 10:30:00] Remove 1 from running list\n"
        self.assertEqual(steam_intervals(log, NOW)[0][2], datetime.datetime(2026, 11, 23, 10, 30))


if __name__ == "__main__":
    unittest.main()
