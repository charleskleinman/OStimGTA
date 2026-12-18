@echo off
setlocal enabledelayedexpansion

rem Builds the installer with PyInstaller (--onefile).
rem   build_launcher.bat            -> tools\dist\OStimGTA_Installer.exe

set "TOOLS_DIR=%~dp0"
if "%TOOLS_DIR:~-1%"=="\" set "TOOLS_DIR=%TOOLS_DIR:~0,-1%"
for %%I in ("%TOOLS_DIR%\..") do set "REPO_ROOT=%%~fI"

set "EXE_NAME=%~1"
if "%EXE_NAME%"=="" set "EXE_NAME=OStimGTA_Installer"
set "LOCAL_ARGS="

echo ============================================================
echo Building %EXE_NAME%.exe (PyInstaller --onefile)
echo Repo root: %REPO_ROOT%
echo ============================================================

if not exist "%TOOLS_DIR%\ostim_icon.ico" (
    echo [Icon] Generating tools\ostim_icon.ico from dist\OStimGTA\icons\logo.png...
    python -c "from PIL import Image; img = Image.open(r'%REPO_ROOT%\dist\OStimGTA\icons\logo.png').convert('RGBA').resize((256, 256), Image.Resampling.LANCZOS); img.save(r'%TOOLS_DIR%\ostim_icon.ico', format='ICO', sizes=[(16,16),(32,32),(48,48),(64,64),(128,128),(256,256)])"
    if errorlevel 1 (
        echo [ERROR] Failed to generate ostim_icon.ico
        exit /b 1
    )
)

pushd "%TOOLS_DIR%"

python -m PyInstaller ^
    --noconfirm ^
    --clean ^
    --onefile ^
    --windowed ^
    --name %EXE_NAME% ^
    --icon "%TOOLS_DIR%\ostim_icon.ico" ^
    --add-data "%TOOLS_DIR%\ostim_icon.ico;." ^
    --paths "%TOOLS_DIR%" ^
    --distpath "%TOOLS_DIR%\dist" ^
    --workpath "%TOOLS_DIR%\build\%EXE_NAME%_work" ^
    --specpath "%TOOLS_DIR%\build" ^
    !LOCAL_ARGS! ^
    --hidden-import inspect_hkx ^
    --hidden-import convert_ostim ^
    --hidden-import bake_contacts ^
    --hidden-import audit_animations ^
    --hidden-import py7zr ^
    --hidden-import PIL.DdsImagePlugin ^
    --hidden-import PIL.PngImagePlugin ^
    --hidden-import PIL.IcoImagePlugin ^
    --exclude-module matplotlib ^
    --exclude-module scipy ^
    --exclude-module pytest ^
    --exclude-module unittest ^
    --exclude-module IPython ^
    --exclude-module jupyter ^
    --exclude-module notebook ^
    --exclude-module pandas ^
    --exclude-module sympy ^
    --exclude-module torch ^
    --exclude-module tensorflow ^
    --exclude-module cv2 ^
    --exclude-module PyQt5 ^
    --exclude-module PyQt6 ^
    --exclude-module PySide6 ^
    "%TOOLS_DIR%\launcher.py"

set "BUILD_RC=%ERRORLEVEL%"
popd

if not "%BUILD_RC%"=="0" (
    echo [ERROR] PyInstaller build failed with exit code %BUILD_RC%
    exit /b %BUILD_RC%
)

echo.
echo ============================================================
echo Build succeeded: %TOOLS_DIR%\dist\%EXE_NAME%.exe
echo ============================================================
dir "%TOOLS_DIR%\dist\%EXE_NAME%.exe"
exit /b 0
