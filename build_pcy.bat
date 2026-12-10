@echo off
setlocal
set "ROOT=%~dp0"
set "GPP=%ROOT%toolchains\mingw64\bin\g++.exe"
"%GPP%" -std=c++20 -O2 -DNDEBUG -static -static-libgcc -static-libstdc++ -municode "%ROOT%pcy.cpp" -o "%ROOT%pcy.exe"
if errorlevel 1 exit /b 1
echo Built pcy.exe (G++ bootstrap; Zig is required for executable output)
