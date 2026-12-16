@echo off
setlocal
cd /d "%~dp0"

set "VODKA_MODS=%LOCALAPPDATA%\VODKA\mods"
set "SRC_ASI=%~dp0OStimGTA.asi"
set "SRC_ASSETS=%~dp0dist\OStimGTA"
set "DST_ASI=%VODKA_MODS%\OStimGTA.asi"
set "DST_ASSETS=%VODKA_MODS%\OStimGTA"

if not exist "%SRC_ASI%" (
    echo [ERROR] "%SRC_ASI%" not found. Run build.bat first.
    exit /b 1
)
if not exist "%SRC_ASSETS%" (
    echo [ERROR] "%SRC_ASSETS%" not found.
    exit /b 2
)

if not exist "%VODKA_MODS%" mkdir "%VODKA_MODS%"

echo === Deploying OStimGTA.asi to "%DST_ASI%" ===
copy /Y "%SRC_ASI%" "%DST_ASI%" >nul
if errorlevel 1 (
    echo [ERROR] Failed to copy OStimGTA.asi ^(file may be locked by running vodka.exe^).
    exit /b 3
)

echo === Syncing dist\OStimGTA to "%DST_ASSETS%" ===
robocopy "%SRC_ASSETS%" "%DST_ASSETS%" /MIR /NFL /NDL /NJH /NJS
if errorlevel 8 (
    echo [ERROR] robocopy failed with exit code %ERRORLEVEL%.
    exit /b 4
)

for %%F in ("%DST_ASI%") do echo === DEPLOY SUCCEEDED: %%~fF (%%~zF bytes) ===
exit /b 0
endlocal
