#!/bin/bash
# 源新鲜度合并设为默认后，重跑主研究（sweep6，400 回合）与补充研究（sweep7，390 回合）
cd /Users/zinger/design_simulation/SwarmSim
O=/Users/zinger/design_simulation/SwarmSim/Saved/exp/sweep6
R="python3 -I -u Tools/est_experiments.py run --dur 600 --gzip --out $O"
$R --scenarios E1,E2,E3,E4,E5,E6 --n 12 --seeds 1-20 || exit 1
$R --scenarios E1,E6 --n 6,24,48 --seeds 1-20 || exit 1
$R --scenarios E1g,E6g --n 12,24 --seeds 1-20 || exit 1
echo SWEEP6_DONE
O=/Users/zinger/design_simulation/SwarmSim/Saved/exp/sweep7
R="python3 -I -u Tools/est_experiments.py run --dur 600 --gzip --out $O"
$R --scenarios E1,E2,E3,E4,E5,E6 --n 12 --seeds 1-20 || exit 1
$R --scenarios E1,E6 --n 24,48 --seeds 1-20 || exit 1
$R --scenarios E1,E6 --n 12,24,48 --seeds 1-10 --size-ber 5e-5 || exit 1
$R --scenarios E1 --n 12 --seeds 1-10 --range-scale 0.6 || exit 1
$R --scenarios E1 --n 24 --seeds 1-10 --range-scale 0.7 || exit 1
$R --scenarios E1 --n 24 --seeds 1-10 --range-scale 1.4 || exit 1
$R --scenarios E1 --n 48 --seeds 1-10 --range-scale 1.4 || exit 1
$R --scenarios E1 --n 48 --seeds 1-10 --range-scale 2.0 || exit 1
echo SWEEP7_DONE
