// tools/installer_stub.cpp — Minimal native launcher for the portable signed-Python installer.
// Runs _installer\pythonw.exe -I _installer\launcher.py with isolated environment variables.
// Zero admin rights, zero self-extraction, zero PyInstaller bootloader.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <string>

static bool fileExists(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR cmdLine, int) {
    wchar_t exePath[32768] = {};
    const DWORD len = GetModuleFileNameW(nullptr, exePath, static_cast<DWORD>(sizeof(exePath) / sizeof(exePath[0])));
    if (len == 0 || len >= (sizeof(exePath) / sizeof(exePath[0]))) {
        MessageBoxW(nullptr, L"Failed to resolve installer path.", L"OStimGTA Installer", MB_ICONERROR | MB_OK);
        return 1;
    }

    std::wstring baseDir(exePath, len);
    const size_t slash = baseDir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        baseDir.resize(slash);
    }

    const std::wstring instDir    = baseDir + L"\\_installer";
    const std::wstring pythonwExe = instDir + L"\\pythonw.exe";
    const std::wstring scriptPath = instDir + L"\\launcher.py";

    if (!fileExists(pythonwExe) || !fileExists(scriptPath)) {
        MessageBoxW(
            nullptr,
            L"Could not find the '_installer' runtime folder next to OStimGTA_Installer.exe.\n\n"
            L"Please extract the ENTIRE .zip archive first and keep the '_installer' folder "
            L"in the same directory as OStimGTA_Installer.exe.",
            L"OStimGTA Installer",
            MB_ICONWARNING | MB_OK);
        return 2;
    }

    // Isolate the embedded Python runtime from any user-installed Python environment.
    SetEnvironmentVariableW(L"PYTHONPATH", nullptr);
    SetEnvironmentVariableW(L"PYTHONHOME", nullptr);
    SetEnvironmentVariableW(L"PYTHONNOUSERSITE", L"1");
    SetEnvironmentVariableW(L"PYTHONDONTWRITEBYTECODE", L"1");
    SetEnvironmentVariableW(L"PYTHONUTF8", L"1");
    SetEnvironmentVariableW(L"TCL_LIBRARY", (instDir + L"\\tcl\\tcl8.6").c_str());
    SetEnvironmentVariableW(L"TK_LIBRARY",  (instDir + L"\\tcl\\tk8.6").c_str());

    std::wstring fullCmd = L"\"" + pythonwExe + L"\" -I \"" + scriptPath + L"\"";
    if (cmdLine && cmdLine[0] != L'\0') {
        fullCmd += L" ";
        fullCmd += cmdLine;
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};

    std::wstring mutableCmd = fullCmd;
    const BOOL ok = CreateProcessW(
        pythonwExe.c_str(),
        &mutableCmd[0],
        nullptr,
        nullptr,
        FALSE,
        0,
        nullptr,
        baseDir.c_str(),
        &si,
        &pi);

    if (!ok) {
        const DWORD err = GetLastError();
        wchar_t msg[512] = {};
        wsprintfW(msg, L"Failed to launch OStimGTA Installer (Win32 error %lu).", err);
        MessageBoxW(nullptr, msg, L"OStimGTA Installer", MB_ICONERROR | MB_OK);
        return 3;
    }

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}
