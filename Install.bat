@echo off
rem Starts the Half Luck installer from this folder.
cd /d "%~dp0"
rem The release ships its own Python in python\ (tools\make_python_bundle.py).
if exist "python\python.exe" (
  if exist "python\pythonw.exe" (
    wscript.exe "%~dp0Install.vbs"
    exit /b
  )
  "python\python.exe" tools\hdexport\wizard.py
  if errorlevel 1 pause
  exit /b
)
set "PY="
where py >nul 2>nul && set "PY=py -3"
if not defined PY where python >nul 2>nul && set "PY=python"
if not defined PY (
  echo Python 3 is not installed. Install it from python.org and run this again.
  pause
  exit /b 1
)
%PY% -c "import PIL, numpy" 2>nul || (
  echo Installing the Python packages the installer needs: Pillow and NumPy
  %PY% -m pip install --user pillow numpy || (pause & exit /b 1)
)
%PY% tools\hdexport\wizard.py
if errorlevel 1 pause
