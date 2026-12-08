#!/bin/bash
# 编译 C++ 模块并（首次）生成材质/关卡资产
set -euo pipefail
cd "$(dirname "$0")"
UE="${UE_ROOT:-/Users/zinger/airsim/UE_5.6}"
bash "$UE/Engine/Build/BatchFiles/Mac/Build.sh" SwarmSimEditor Mac Development "$PWD/SwarmSim.uproject" -architecture=arm64 -waitmutex
if [[ ! -f Content/SwarmSim/Maps/SwarmArena.umap || "${1:-}" == "--assets" ]]; then
  "$UE/Engine/Binaries/Mac/UnrealEditor-Cmd" "$PWD/SwarmSim.uproject" -run=pythonscript -script="$PWD/Scripts/setup_assets.py" -unattended -nop4 -nosplash
fi
echo "完成。运行 ./run.command 启动仿真。"
