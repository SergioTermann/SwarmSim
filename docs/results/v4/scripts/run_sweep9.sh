#!/bin/bash
# 第五轮：主研究设计（400 回合），收集年龄/分区感知变体与理想化对照（orEMA/orNow）及混合权重诊断
cd /Users/zinger/design_simulation/SwarmSim
O=/Users/zinger/design_simulation/SwarmSim/Saved/exp/sweep9
R="python3 -I -u Tools/est_experiments.py run --dur 600 --gzip --out $O"
for i in 1 2 3; do
  if ! nc -z 127.0.0.1 9872 2>/dev/null; then
    ./run.command 1280 720 > Saved/exp/sim_run.log 2>&1 &
    for k in $(seq 1 90); do nc -z 127.0.0.1 9872 2>/dev/null && break; sleep 4; done
  fi
  $R --scenarios E1,E2,E3,E4,E5,E6 --n 12 --seeds 1-20 && \
  $R --scenarios E1,E6 --n 6,24,48 --seeds 1-20 && \
  $R --scenarios E1g,E6g --n 12,24 --seeds 1-20 && break
  sleep 10
done
echo SWEEP9_DONE
