#!/bin/bash
# 第二轮 TCYB 审稿：冻结设计的新种子验证（21–40）、新任务模板（子群数 2/6）、Flooding 调参选参（种子 1–10）；事件仿真内确定性注入
cd /Users/zinger/design_simulation/SwarmSim
O=/Users/zinger/design_simulation/SwarmSim/Saved/exp/sweep10
R="python3 -I -u Tools/est_experiments.py run --dur 600 --gzip --sched --out $O"
for i in 1 2 3; do
  if ! nc -z 127.0.0.1 9872 2>/dev/null; then
    ./run.command 1280 720 > Saved/exp/sim_run.log 2>&1 &
    for k in $(seq 1 90); do nc -z 127.0.0.1 9872 2>/dev/null && break; sleep 4; done
  fi
  $R --scenarios E1,E2,E3,E4,E5,E6 --n 12 --seeds 21-40 && \
  $R --scenarios E1,E6 --n 24,48 --seeds 21-40 && \
  $R --scenarios E1,E6 --n 24 --seeds 21-40 --groups 2 && \
  $R --scenarios E1,E6 --n 24 --seeds 21-40 --groups 6 && \
  $R --scenarios E1,E2,E3,E4,E5,E6 --n 12 --seeds 1-10 && \
  $R --scenarios E1,E6 --n 24,48 --seeds 1-10 && break
  sleep 10
done
echo SWEEP10_DONE
