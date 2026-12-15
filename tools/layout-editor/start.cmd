@echo off
setlocal
cd /d "%~dp0..\.."
if exist "node_modules\electron\dist\electron.exe" (
  start "" "node_modules\electron\dist\electron.exe" tools\layout-editor\main.js %*
) else (
  start "" /b npx --yes electron@38 tools\layout-editor\main.js %*
)
endlocal
