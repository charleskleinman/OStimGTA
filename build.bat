@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
    echo [ERROR] Failed to initialize Visual Studio 2022 x64 environment.
    exit /b 1
)
cd /d "%~dp0"

echo === Building sdk\ViceHook.lib ===
lib /nologo /machine:x64 /def:sdk\ViceHook.def /out:sdk\ViceHook.lib
if errorlevel 1 (
    echo [ERROR] Failed to build sdk\ViceHook.lib.
    exit /b 2
)

echo === Compiling OStimGTA.asi ===
cl /nologo /std:c++20 /O2 /MT /EHa /utf-8 /W4 /WX- /Isrc /Isdk /LD src\OStimGTA.cpp /Fe:OStimGTA.asi /link sdk\ViceHook.lib user32.lib kernel32.lib gdi32.lib
if errorlevel 1 (
    echo [ERROR] Compilation or linking failed.
    exit /b 3
)

echo === IMPORTS OF OStimGTA.asi ===
dumpbin /nologo /imports OStimGTA.asi | findstr /I "ViceHook.dll scriptRegister scriptUnregister scriptWait nativeInit nativePush64 nativeCall nativeExists keyboardHandler showNotification logLine getGameBase drawRect drawText"

for %%F in (OStimGTA.asi) do echo === BUILD SUCCEEDED: %%F (%%~zF bytes) ===
endlocal
