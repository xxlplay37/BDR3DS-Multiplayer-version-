@echo off
rem Starts the BR3DS Builder (builder\br3ds_builder.py) with whatever Python 3 there is.
cd /d "%~dp0"

set PY=py -3
py -3 -c "import sys, tkinter; sys.exit(sys.version_info < (3, 9))" >nul 2>nul
if %errorlevel%==0 goto start
set PY=python
python -c "import sys, tkinter; sys.exit(sys.version_info < (3, 9))" >nul 2>nul
if %errorlevel%==0 goto start

echo Python 3.9 or later is needed: get it from https://www.python.org/downloads/
echo and tick "Add python.exe to PATH" while installing. Then start this again.
echo.
echo Il faut Python 3.9 ou plus : prends-le sur https://www.python.org/downloads/
echo et coche "Add python.exe to PATH" pendant l'installation. Puis relance ce fichier.
start "" https://www.python.org/downloads/
pause
exit /b 1

:start
%PY% builder\br3ds_builder.py %*
if not %errorlevel%==0 pause
