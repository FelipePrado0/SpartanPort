"""Repository paths for the Python tests (run: python3 -m unittest discover -s tests)."""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
if str(ROOT / 'scripts') not in sys.path:
    sys.path.insert(0, str(ROOT / 'scripts'))

if sys.platform == 'win32':
    import ctypes
    # Child programs inherit it: a missing DLL or a crash fails the test instead of opening a window.
    ctypes.windll.kernel32.SetErrorMode(0x8003)  # FAILCRITICALERRORS | NOGPFAULTERRORBOX | NOOPENFILEERRORBOX
