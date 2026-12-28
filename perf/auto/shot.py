"""Screenshot of the running game window: python perf/auto/shot.py <out.png>.
perf/auto/ab_sessions.sh uses it to capture both sides of a toggle bit in the same session."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import run_scenario  # noqa: E402
import window  # noqa: E402

hwnd = window.find(run_scenario.probe_pids())
if not hwnd or not window.capture(hwnd, sys.argv[1]):
    sys.exit("no game window to capture")
