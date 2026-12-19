#!/bin/bash
cd /Users/zinger/design_simulation/SwarmSim
B=/Users/zinger/design_simulation/SwarmSim/Saved/exp/sweep8
R="python3 -I -u Tools/est_experiments.py run --dur 600 --gzip --scenarios E1,E6 --n 12,24,48 --seeds 1-10"
$R --out $B/base || exit 1
$R --out $B/mac2 --mac-rate 2e6 --mac-mtu 250 || exit 1
$R --out $B/mac6 --mac-rate 6e6 --mac-mtu 1500 || exit 1
echo SWEEP8_DONE
