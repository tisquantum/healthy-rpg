@echo off
rem One-click build of the launcher exe: build\launcher\HealthyRPG-Launcher.exe (tools\build_launcher.py).
rem Uses .venv when it exists, else the Python on PATH. Extra arguments go to the script (--install-to GAME_DIR).
setlocal
cd /d "%~dp0"
set PY=python
if exist ".venv\Scripts\python.exe" set PY=.venv\Scripts\python.exe
%PY% tools\build_launcher.py %*
if errorlevel 1 (
    echo.
    echo Launcher build failed.
    pause
    exit /b 1
)
endlocal
