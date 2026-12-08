#!/bin/bash
# 在 UE 编辑器中打开工程（可在编辑器内 Play）
cd "$(dirname "$0")"
UE="${UE_ROOT:-/Users/zinger/airsim/UE_5.6}"
exec "$UE/Engine/Binaries/Mac/UnrealEditor.app/Contents/MacOS/UnrealEditor" "$PWD/SwarmSim.uproject"
