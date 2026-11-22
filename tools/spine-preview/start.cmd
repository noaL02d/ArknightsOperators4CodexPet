@echo off
setlocal
cd /d "%~dp0..\.."
if "%~1"=="" (
  echo usage: start.cmd ^<animation^> ^<time^> ^<out.png^> [base^|battle] [scale]
  exit /b 1
)
npx --yes electron@38 tools\spine-preview\main.js %*
endlocal
