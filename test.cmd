@echo off
setlocal
cd /d "%~dp0"
call "%~dp0build.cmd"
if errorlevel 1 exit /b 1
if not exist build\test-run\data mkdir build\test-run\data
g++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -static-libgcc -static-libstdc++ tests\native.cpp src\quant.cpp src\scenario.cpp src\analysis.cpp src\factor_model.cpp -o build\native-test.exe
if errorlevel 1 exit /b 1
pushd build\test-run
..\native-test.exe
set TEST_RESULT=%errorlevel%
popd
if not "%TEST_RESULT%"=="0" exit /b %TEST_RESULT%
node --test tests\mcp.test.mjs tests\analysis.test.mjs
exit /b %errorlevel%
