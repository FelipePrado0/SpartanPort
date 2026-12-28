"""Whether a test window had the GPU to itself.

  gpu_clean.py wait               blocks until no Steam game runs and no other program loads the GPU
  gpu_clean.py check START [END]  prints CLEAN, or DIRTY with the reasons, for that window (local time
                                  "YYYY-MM-DD HH:MM:SS"; END defaults to now): a Steam game running at
                                  any moment of it, or another program loading the GPU right now.

The Steam log (gameprocess_log.txt) records every game process it tracks, so a game started in the
middle of a run is caught afterwards, which the one-time load check before a run cannot see.
"""
import datetime
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run_scenario import BUSY_GPU_PCT, other_gpu_load  # noqa: E402

STEAM_LOGS = [
    os.path.join(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"), "Steam", "logs",
                 "gameprocess_log.txt"),
    os.path.expanduser("~/.local/share/Steam/logs/gameprocess_log.txt"),
]
LINE = re.compile(r"^\[(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d)\] (.*)$")


STALE = datetime.timedelta(hours=12)


def steam_intervals(text, now):
    """[(app, start, end)] of the games Steam tracked; end is `now` while a game still runs. A game
    ends when its last tracked process goes or Steam removes it from the running list. One left open
    for more than STALE is a leftover of an earlier Steam session (its end was never logged)."""
    running, pids, out = {}, {}, []
    for raw in text.splitlines():
        m = LINE.match(raw.strip())
        if not m:
            continue
        when = datetime.datetime.strptime(m.group(1), "%Y-%m-%d %H:%M:%S")
        msg = m.group(2)
        add = re.match(r"AppID (\d+) adding PID (\d+)", msg)
        gone = re.match(r"AppID (\d+) no longer tracking PID (\d+)", msg)
        remove = re.match(r"Remove (\d+) from running list", msg)
        if add:
            app = add.group(1)
            running.setdefault(app, when)
            pids.setdefault(app, set()).add(add.group(2))
        elif gone:
            app = gone.group(1)
            pids.get(app, set()).discard(gone.group(2))
            if app in running and not pids.get(app):
                out.append((app, running.pop(app), when))
        elif remove and remove.group(1) in running:
            out.append((remove.group(1), running.pop(remove.group(1)), when))
            pids.pop(remove.group(1), None)
    out += [(app, start, now) for app, start in running.items() if now - start <= STALE]
    return out


def steam_games(start, end):
    """Games Steam ran at some moment of [start, end]."""
    now = datetime.datetime.now()
    found = []
    for path in STEAM_LOGS:
        try:
            text = open(path, encoding="utf-8", errors="replace").read()
        except OSError:
            continue
        found += [(app, s, e) for app, s, e in steam_intervals(text, now) if s <= end and e >= start]
    return found


def reasons(start, end):
    out = [f"Steam game {app} ran {s:%H:%M:%S}-{e:%H:%M:%S}" for app, s, e in steam_games(start, end)]
    busy = {k: v for k, v in other_gpu_load().items() if v >= BUSY_GPU_PCT}
    if busy:
        out.append(f"GPU load now: {busy}")
    return out


def main(argv):
    if len(argv) >= 2 and argv[1] == "wait":
        clean, said = 0, False
        while clean < 3:
            now = datetime.datetime.now()
            why = reasons(now, now)
            if why:
                if not said:
                    print("waiting:", "; ".join(why), flush=True)
                said, clean = True, 0
                time.sleep(30)
            else:
                clean += 1
                time.sleep(5)
        print("GPU free", flush=True)
        return 0
    if len(argv) >= 3 and argv[1] == "check":
        start = datetime.datetime.strptime(argv[2], "%Y-%m-%d %H:%M:%S")
        end = datetime.datetime.strptime(argv[3], "%Y-%m-%d %H:%M:%S") if len(argv) > 3 else datetime.datetime.now()
        why = reasons(start, end)
        print("DIRTY: " + "; ".join(why) if why else "CLEAN")
        if not any(os.path.exists(path) for path in STEAM_LOGS):
            print("no Steam log found: Steam games were not checked")
        return 1 if why else 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
