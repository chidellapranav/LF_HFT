@echo off
setlocal
cd /d "%~dp0"
if not exist build\lfhft.exe (
  call "%~dp0build.cmd"
  if errorlevel 1 exit /b 1
)
build\lfhft.exe %*
exit /b %errorlevel%
