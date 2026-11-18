@echo off
setlocal
cd /d "%~dp0..\.."
start "" /b npx --yes electron@38 tools\layout-editor\main.js
endlocal
