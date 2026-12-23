@echo off
setlocal
if not defined UE_ROOT (
    for /f "tokens=2,*" %%A in ('reg query "HKLM\SOFTWARE\EpicGames\Unreal Engine\5.7" /v InstalledDirectory 2^>nul') do set "UE_ROOT=%%B"
)
set "EDITOR=%UE_ROOT%\Engine\Binaries\Win64\UnrealEditor.exe"
if not exist "%EDITOR%" (
    echo Set UE_ROOT to the Unreal Engine installation directory.
    pause
    exit /b 1
)
set "SIZE=-ResX=2560 -ResY=1440"
if /i "%~1"=="-1080p" set "SIZE=-ResX=1920 -ResY=1080"
start "" "%EDITOR%" "%~dp0SwarmSim.uproject" -game -windowed %SIZE% -enablehighdpi -nosplash %*
