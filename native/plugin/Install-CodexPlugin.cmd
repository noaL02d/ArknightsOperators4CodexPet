@echo off
setlocal
pushd "%~dp0" || exit /b 1
where codex >nul 2>nul
if errorlevel 1 (
  echo Codex was not found on PATH. Install or update the Codex CLI first.
  goto failed
)
call codex plugin marketplace add .
if errorlevel 1 goto failed
call codex plugin add arknights-pet@arknights-local
if errorlevel 1 goto failed
echo.
echo Review and trust the Arknights Pet hooks in Codex Settings or /hooks.
echo Start a new local chat and send a prompt to launch the pet.
popd
pause
exit /b 0
:failed
popd
pause
exit /b 1
