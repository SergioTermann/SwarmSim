#!/bin/bash
# 启动仿真（独立窗口）。参数：可选分辨率，例如 ./run.command 2560 1440；加 -fullscreen 全屏
cd "$(dirname "$0")"
UE="${UE_ROOT:-/Users/zinger/airsim/UE_5.6}"
W="${1:-1920}"; H="${2:-1080}"
exec "$UE/Engine/Binaries/Mac/UnrealEditor.app/Contents/MacOS/UnrealEditor" "$PWD/SwarmSim.uproject" \
  -game -windowed -ResX="$W" -ResY="$H" -nosplash -ddc=InstalledNoZenLocalFallback "${@:3}"
