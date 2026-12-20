#!/bin/bash
cd /Users/zinger/design_simulation/SwarmSim
if ! nc -z 127.0.0.1 9872 2>/dev/null; then
  ./run.command 1280 720 > Saved/exp/sim_run.log 2>&1 &
  for k in $(seq 1 90); do nc -z 127.0.0.1 9872 2>/dev/null && break; sleep 4; done
fi
python3 -I -u Tools/est_experiments.py run --dur 600 --gzip --sched --out Saved/exp/test_rsfix --scenarios E1,E6 --n 12,24,48 --seeds 21-26
echo RSFIX_DONE
