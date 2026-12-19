#!/bin/bash
# 源新鲜度合并设为默认后，由 sweep6（主研究）与 sweep7（补充研究）重算全部结果、表格与图
set -e
cd /Users/zinger/design_simulation/SwarmSim
M=Saved/exp/sweep6
S=Saved/exp/sweep7
R=docs/results/v2
P=docs/paper
PY="python3 -I"
mkdir -p $R
part=${1:-all}

if [ $part = all -o $part = main ]; then
  $PY Tools/est_experiments.py report --dir $M > $R/main_report.txt
  $PY Tools/est_experiments.py calibrate --dir $M --train 1-8 --cal 9-14 --test 15-20 --n 12 --stride 2 --out $R/calibration.json
  $PY Tools/est_review.py $M $R
  $PY Tools/est_paper_tables.py $M/aggregate.csv $R/review_summary.json $P/tables
  $PY Tools/est_paper_figs.py summary $M/aggregate.csv $P/fig_scaling.pdf
  $PY Tools/est_paper_figs.py pareto $M/aggregate.csv $P/fig_pareto.pdf
  $PY Tools/est_paper_figs.py ts $M $R/calibration.json E6_n12_s15 $P/fig_timeseries.pdf
  $PY Tools/est_paper_figs.py reliability $M $R/calibration.json $P/fig_reliability.pdf
  $PY Tools/est_review2.py offline $M $R
  $PY Tools/est_sci_decomp.py $M 12 48 > $R/sci_decomp_E1.txt
  $PY Tools/est_review4.py $M $R
  gzip -c $M/aggregate.csv > $R/aggregate_main.csv.gz
  echo MAIN_DONE
fi

if [ $part = all -o $part = supp ]; then
  $PY Tools/est_experiments.py report --dir $S > $R/supp_report.txt
  $PY Tools/est_review2.py sweep4 $S $R
  $PY Tools/est_review3.py $S $R
  R3_REF=AMDE-noFresh $PY Tools/est_review3.py $S $R
  $PY Tools/est_paper_tables2.py $R/review2_sweep4.json $R/review3.json $P/tables $R/review3_AMDE-noFresh.json
  gzip -c $S/aggregate.csv > $R/aggregate_supp.csv.gz
  echo SUPP_DONE
fi
