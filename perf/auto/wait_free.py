"""Blocks until the GPU is free: no other program at BUSY_GPU_PCT or more for 3 checks in a row
(the harness's own detector in run_scenario.py). Prints what it waited for."""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run_scenario import BUSY_GPU_PCT, other_gpu_load  # noqa: E402

clean = 0
waited = False
while clean < 3:
    busy = {k: v for k, v in other_gpu_load().items() if v >= BUSY_GPU_PCT}
    if busy:
        if not waited:
            print("waiting for a free GPU:", busy, flush=True)
        waited = True
        clean = 0
        time.sleep(30)
    else:
        clean += 1
        time.sleep(5)
if waited:
    print("GPU free", flush=True)
