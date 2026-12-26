@echo off
setlocal
cd /d "%~dp0"
if not exist build mkdir build
g++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -static-libgcc -static-libstdc++ src\main.cpp src\quant.cpp src\scenario.cpp src\analysis.cpp src\factor_model.cpp -o build\lfhft.exe
exit /b %errorlevel%
