@echo off
setlocal
set "ROOT=%~dp0"
set "ZIG=%LOCALAPPDATA%\Programs\PRCYTERAS\zig\zig.exe"

if not exist "%ZIG%" (
    echo Zig was not found at "%ZIG%".
    echo Install Zig or edit this script to point to zig.exe.
    exit /b 1
)

pushd "%ROOT%"
"%ZIG%" rc /fo pcy_setup.res pcy_setup.rc
if errorlevel 1 (
    popd
    exit /b 1
)

"%ZIG%" c++ -O2 -std=c++20 -municode pcy_setup.cpp pcy_setup.res -o PCY-Setup.exe -ladvapi32 -luser32
if errorlevel 1 (
    popd
    exit /b 1
)

popd
echo Created "%ROOT%PCY-Setup.exe".
