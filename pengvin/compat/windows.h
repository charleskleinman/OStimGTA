// pengvin/compat/windows.h — Linux Win32 & Win64-ABI compatibility layer for OStimGTA on PengVIn.
// Allows OStimGTA's existing engine headers (skeleton_engine.h, undress_metaped.h, facial_engine.h,
// sigscan.h, freecam.h, ui_overlay.h, etc.) to compile natively as an x86-64 Linux ELF .so.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <deque>
#include <dirent.h>
#include <errno.h>
#include <filesystem>
#include <fnmatch.h>
#include <fstream>
#include <functional>
#include <immintrin.h>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <pthread.h>
#include <queue>
#include <sched.h>
#include <setjmp.h>
#include <sstream>
#include <string>
#include <string_view>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <type_traits>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "pengvin_bridge.h"

// ---- Calling conventions & MSVC keyword shims ----
#ifndef __fastcall
#define __fastcall __attribute__((ms_abi))
#endif
#ifndef WINAPI
#define WINAPI
#endif
#ifndef APIENTRY
#define APIENTRY
#endif
#ifndef CALLBACK
#define CALLBACK
#endif
#ifndef __cdecl
#define __cdecl
#endif
#ifndef __declspec
#define __declspec(x)
#endif

// ---- Basic Win32 scalar & handle types ----
typedef int                BOOL;
typedef uint8_t            BYTE;
typedef uint16_t           WORD;
typedef uint32_t           DWORD;
typedef uint64_t           DWORD64;
typedef uint64_t           ULONGLONG;
typedef int16_t            SHORT;
typedef uint16_t           USHORT;
typedef int32_t            LONG;
typedef int64_t            LONG64;
typedef int64_t            LONGLONG;
typedef uint32_t           UINT;
typedef uint32_t           ULONG;
typedef uintptr_t          ULONG_PTR;
typedef intptr_t           LONG_PTR;
typedef intptr_t           LPARAM;
typedef uintptr_t          WPARAM;
typedef intptr_t           LRESULT;
typedef uint16_t           LANGID;
typedef void*              HANDLE;
typedef void*              HMODULE;
typedef void*              HINSTANCE;
typedef void*              HWND;
typedef void*              LPVOID;
typedef const void*        LPCVOID;
typedef void*              FARPROC;
typedef char*              LPSTR;
typedef const char*        LPCSTR;
typedef wchar_t*           LPWSTR;
typedef const wchar_t*     LPCWSTR;

#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif
#ifndef MAX_PATH
#define MAX_PATH 4096
#endif
#ifndef CP_UTF8
#define CP_UTF8 65001u
#endif

#define INVALID_HANDLE_VALUE    ((HANDLE)(intptr_t)-1)
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#define FILE_ATTRIBUTE_DIRECTORY 0x00000010u
#define FILE_ATTRIBUTE_NORMAL    0x00000080u
#define MOVEFILE_REPLACE_EXISTING 0x00000001u

#define DLL_PROCESS_ATTACH 1u
#define DLL_PROCESS_DETACH 0u

// ---- Memory protection & VirtualQuery constants ----
#define PAGE_NOACCESS          0x01u
#define PAGE_READONLY          0x02u
#define PAGE_READWRITE         0x04u
#define PAGE_WRITECOPY         0x08u
#define PAGE_EXECUTE           0x10u
#define PAGE_EXECUTE_READ      0x20u
#define PAGE_EXECUTE_READWRITE 0x40u
#define PAGE_EXECUTE_WRITECOPY 0x80u
#define PAGE_GUARD             0x100u

#define MEM_COMMIT  0x1000u
#define MEM_RESERVE 0x2000u
#define MEM_RELEASE 0x8000u
#define MEM_FREE    0x10000u
#define MEM_PRIVATE 0x20000u
#define MEM_MAPPED  0x40000u
#define MEM_IMAGE   0x1000000u

#define SM_CXSCREEN 0
#define SM_CYSCREEN 1

// ---- Structs ----
typedef struct tagPOINT {
    LONG x;
    LONG y;
} POINT;

typedef struct tagRECT {
    LONG left;
    LONG top;
    LONG right;
    LONG bottom;
} RECT;

typedef union _LARGE_INTEGER {
    struct {
        DWORD LowPart;
        LONG  HighPart;
    };
    LONGLONG QuadPart;
} LARGE_INTEGER;

typedef struct _MEMORY_BASIC_INFORMATION {
    LPVOID BaseAddress;
    LPVOID AllocationBase;
    DWORD  AllocationProtect;
    size_t RegionSize;
    DWORD  State;
    DWORD  Protect;
    DWORD  Type;
} MEMORY_BASIC_INFORMATION;

typedef struct _RUNTIME_FUNCTION {
    DWORD BeginAddress;
    DWORD EndAddress;
    DWORD UnwindData;
} RUNTIME_FUNCTION;

typedef struct _WIN32_FIND_DATAA {
    DWORD dwFileAttributes;
    char  cFileName[MAX_PATH];
} WIN32_FIND_DATAA;

typedef struct _WIN32_FIND_DATAW {
    DWORD   dwFileAttributes;
    wchar_t cFileName[MAX_PATH];
} WIN32_FIND_DATAW;

// ---- PE32+ structures (used read-only by src/sigscan.h on PengVIn's mapped Win64 title image) ----
#define IMAGE_DOS_SIGNATURE            0x5A4Du
#define IMAGE_NT_SIGNATURE             0x00004550u
#define IMAGE_NT_OPTIONAL_HDR64_MAGIC  0x020Bu
#define IMAGE_SCN_MEM_EXECUTE          0x20000000u
#define IMAGE_NUMBEROF_DIRECTORY_ENTRIES 16

typedef struct _IMAGE_DOS_HEADER {
    WORD e_magic;
    WORD e_cblp;
    WORD e_cp;
    WORD e_crlc;
    WORD e_cparhdr;
    WORD e_minalloc;
    WORD e_maxalloc;
    WORD e_ss;
    WORD e_sp;
    WORD e_csum;
    WORD e_ip;
    WORD e_cs;
    WORD e_lfarlc;
    WORD e_ovno;
    WORD e_res[4];
    WORD e_oemid;
    WORD e_oeminfo;
    WORD e_res2[10];
    LONG e_lfanew;
} IMAGE_DOS_HEADER;

typedef struct _IMAGE_FILE_HEADER {
    WORD  Machine;
    WORD  NumberOfSections;
    DWORD TimeDateStamp;
    DWORD PointerToSymbolTable;
    DWORD NumberOfSymbols;
    WORD  SizeOfOptionalHeader;
    WORD  Characteristics;
} IMAGE_FILE_HEADER;

typedef struct _IMAGE_DATA_DIRECTORY {
    DWORD VirtualAddress;
    DWORD Size;
} IMAGE_DATA_DIRECTORY;

typedef struct _IMAGE_OPTIONAL_HEADER64 {
    WORD      Magic;
    BYTE      MajorLinkerVersion;
    BYTE      MinorLinkerVersion;
    DWORD     SizeOfCode;
    DWORD     SizeOfInitializedData;
    DWORD     SizeOfUninitializedData;
    DWORD     AddressOfEntryPoint;
    DWORD     BaseOfCode;
    ULONGLONG ImageBase;
    DWORD     SectionAlignment;
    DWORD     FileAlignment;
    WORD      MajorOperatingSystemVersion;
    WORD      MinorOperatingSystemVersion;
    WORD      MajorImageVersion;
    WORD      MinorImageVersion;
    WORD      MajorSubsystemVersion;
    WORD      MinorSubsystemVersion;
    DWORD     Win32VersionValue;
    DWORD     SizeOfImage;
    DWORD     SizeOfHeaders;
    DWORD     CheckSum;
    WORD      Subsystem;
    WORD      DllCharacteristics;
    ULONGLONG SizeOfStackReserve;
    ULONGLONG SizeOfStackCommit;
    ULONGLONG SizeOfHeapReserve;
    ULONGLONG SizeOfHeapCommit;
    DWORD     LoaderFlags;
    DWORD     NumberOfRvaAndSizes;
    IMAGE_DATA_DIRECTORY DataDirectory[IMAGE_NUMBEROF_DIRECTORY_ENTRIES];
} IMAGE_OPTIONAL_HEADER64;

typedef struct _IMAGE_NT_HEADERS64 {
    DWORD                   Signature;
    IMAGE_FILE_HEADER       FileHeader;
    IMAGE_OPTIONAL_HEADER64 OptionalHeader;
} IMAGE_NT_HEADERS64;

typedef struct _IMAGE_SECTION_HEADER {
    BYTE Name[8];
    union {
        DWORD PhysicalAddress;
        DWORD VirtualSize;
    } Misc;
    DWORD VirtualAddress;
    DWORD SizeOfRawData;
    DWORD PointerToRawData;
    DWORD PointerToRelocations;
    DWORD PointerToLinenumbers;
    WORD  NumberOfRelocations;
    WORD  NumberOfLinenumbers;
    DWORD Characteristics;
} IMAGE_SECTION_HEADER;

// ---- Virtual Key Codes (matching Win32 winuser.h & PengVIn VK codes) ----
#define VK_LBUTTON    0x01
#define VK_RBUTTON    0x02
#define VK_MBUTTON    0x04
#define VK_XBUTTON1   0x05
#define VK_XBUTTON2   0x06
#define VK_BACK       0x08
#define VK_TAB        0x09
#define VK_RETURN     0x0D
#define VK_SHIFT      0x10
#define VK_CONTROL    0x11
#define VK_MENU       0x12
#define VK_PAUSE      0x13
#define VK_CAPITAL    0x14
#define VK_ESCAPE     0x1B
#define VK_SPACE      0x20
#define VK_PRIOR      0x21
#define VK_NEXT       0x22
#define VK_END        0x23
#define VK_HOME       0x24
#define VK_LEFT       0x25
#define VK_UP         0x26
#define VK_RIGHT      0x27
#define VK_DOWN       0x28
#define VK_INSERT     0x2D
#define VK_DELETE     0x2E
#define VK_NUMPAD0    0x60
#define VK_NUMPAD1    0x61
#define VK_NUMPAD2    0x62
#define VK_NUMPAD3    0x63
#define VK_NUMPAD4    0x64
#define VK_NUMPAD5    0x65
#define VK_NUMPAD6    0x66
#define VK_NUMPAD7    0x67
#define VK_NUMPAD8    0x68
#define VK_NUMPAD9    0x69
#define VK_MULTIPLY   0x6A
#define VK_ADD        0x6B
#define VK_SEPARATOR  0x6C
#define VK_SUBTRACT   0x6D
#define VK_DECIMAL    0x6E
#define VK_DIVIDE     0x6F
#define VK_F1         0x70
#define VK_F2         0x71
#define VK_F3         0x72
#define VK_F4         0x73
#define VK_F5         0x74
#define VK_F6         0x75
#define VK_F7         0x76
#define VK_F8         0x77
#define VK_F9         0x78
#define VK_F10        0x79
#define VK_F11        0x7A
#define VK_F12        0x7B
#define VK_F13        0x7C
#define VK_F14        0x7D
#define VK_F15        0x7E
#define VK_F16        0x7F
#define VK_F17        0x80
#define VK_F18        0x81
#define VK_F19        0x82
#define VK_F20        0x83
#define VK_F21        0x84
#define VK_F22        0x85
#define VK_F23        0x86
#define VK_F24        0x87
#define VK_NUMLOCK    0x90
#define VK_SCROLL     0x91
#define VK_LSHIFT     0xA0
#define VK_RSHIFT     0xA1
#define VK_LCONTROL   0xA2
#define VK_RCONTROL   0xA3
#define VK_LMENU      0xA4
#define VK_RMENU      0xA5
#define VK_OEM_1      0xBA
#define VK_OEM_PLUS   0xBB
#define VK_OEM_COMMA  0xBC
#define VK_OEM_MINUS  0xBD
#define VK_OEM_PERIOD 0xBE
#define VK_OEM_2      0xBF
#define VK_OEM_3      0xC0
#define VK_GAMEPAD_A                         0xC3
#define VK_GAMEPAD_B                         0xC4
#define VK_GAMEPAD_X                         0xC5
#define VK_GAMEPAD_Y                         0xC6
#define VK_GAMEPAD_RIGHT_SHOULDER            0xC7
#define VK_GAMEPAD_LEFT_SHOULDER             0xC8
#define VK_GAMEPAD_LEFT_TRIGGER              0xC9
#define VK_GAMEPAD_RIGHT_TRIGGER             0xCA
#define VK_GAMEPAD_DPAD_UP                   0xCB
#define VK_GAMEPAD_DPAD_DOWN                 0xCC
#define VK_GAMEPAD_DPAD_LEFT                 0xCD
#define VK_GAMEPAD_DPAD_RIGHT                0xCE
#define VK_GAMEPAD_MENU                      0xCF
#define VK_GAMEPAD_VIEW                      0xD0
#define VK_GAMEPAD_LEFT_THUMBSTICK_BUTTON    0xD1
#define VK_GAMEPAD_RIGHT_THUMBSTICK_BUTTON   0xD2
#define VK_OEM_4      0xDB
#define VK_OEM_5      0xDC
#define VK_OEM_6      0xDD
#define VK_OEM_7      0xDE
#define VK_OEM_8      0xDF

// ---- XInput / Gamepad button bitmasks ----
#define XINPUT_GAMEPAD_DPAD_UP        0x0001u
#define XINPUT_GAMEPAD_DPAD_DOWN      0x0002u
#define XINPUT_GAMEPAD_DPAD_LEFT      0x0004u
#define XINPUT_GAMEPAD_DPAD_RIGHT     0x0008u
#define XINPUT_GAMEPAD_START          0x0010u
#define XINPUT_GAMEPAD_BACK           0x0020u
#define XINPUT_GAMEPAD_LEFT_THUMB     0x0040u
#define XINPUT_GAMEPAD_RIGHT_THUMB    0x0080u
#define XINPUT_GAMEPAD_LEFT_SHOULDER  0x0100u
#define XINPUT_GAMEPAD_RIGHT_SHOULDER 0x0200u
#define XINPUT_GAMEPAD_A              0x1000u
#define XINPUT_GAMEPAD_B              0x2000u
#define XINPUT_GAMEPAD_X              0x4000u
#define XINPUT_GAMEPAD_Y              0x8000u

// ---- Language IDs (used by src/i18n.h) ----
#define PRIMARYLANGID(lgid) ((WORD)((lgid) & 0x03FFu))
#define SUBLANGID(lgid)     ((WORD)(((lgid) >> 10) & 0x003Fu))
#define LANG_ENGLISH        0x09u
#define LANG_FRENCH         0x0Cu
#define LANG_GERMAN         0x07u
#define LANG_ITALIAN        0x10u
#define LANG_SPANISH        0x0Au
#define LANG_PORTUGUESE     0x16u
#define LANG_POLISH         0x15u
#define LANG_RUSSIAN        0x19u
#define LANG_KOREAN         0x12u
#define LANG_JAPANESE       0x11u
#define LANG_CHINESE        0x04u
#define SUBLANG_CHINESE_TRADITIONAL 0x01u
#define SUBLANG_CHINESE_HONGKONG    0x03u
#define SUBLANG_CHINESE_MACAU       0x05u

// ---- SEH emulation (__try / __except) backed by chained SIGSEGV/SIGBUS guard ----
// OStimGTA isolates all __try/__except inside pure-C leaf functions (no C++ destructors).
struct PvSehGuard {
    sigjmp_buf    state;
    PvSehGuard*   previous = nullptr;
    volatile bool armed    = false;
    PvSehGuard() noexcept;
    ~PvSehGuard() noexcept;
    bool arm() noexcept {
        armed = true;
        return true;
    }
};

#define EXCEPTION_EXECUTE_HANDLER 1
#undef __try
#define __try        if (PvSehGuard _pvSehGuard; sigsetjmp(_pvSehGuard.state, 0) == 0 && _pvSehGuard.arm())
#define __except(x)  else

// ---- CRT compatibility shims ----
#ifndef _stricmp
inline int _stricmp(const char* a, const char* b) { return strcasecmp(a ? a : "", b ? b : ""); }
#endif
#ifndef _strnicmp
inline int _strnicmp(const char* a, const char* b, size_t n) { return strncasecmp(a ? a : "", b ? b : "", n); }
#endif
#ifndef _strtoui64
inline uint64_t _strtoui64(const char* s, char** end, int base) { return std::strtoull(s, end, base); }
#endif
inline int _wcsicmp(const wchar_t* a, const wchar_t* b) {
    if (!a) a = L"";
    if (!b) b = L"";
    while (*a || *b) {
        const wint_t x = towlower(*a++);
        const wint_t y = towlower(*b++);
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}
inline int fopen_s(FILE** out, const char* path, const char* mode) {
    if (!out) return EINVAL;
    *out = nullptr;
    if (!path || !mode) return EINVAL;
    const std::string np = ostim::pv::normPath(path);
    *out = std::fopen(np.c_str(), mode);
    return (*out != nullptr) ? 0 : errno;
}

// ---- Timing, threads & atomics ----
inline ULONGLONG GetTickCount64() {
    using namespace std::chrono;
    return static_cast<ULONGLONG>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}
inline DWORD GetTickCount() { return static_cast<DWORD>(GetTickCount64()); }

inline BOOL QueryPerformanceFrequency(LARGE_INTEGER* out) {
    if (!out) return FALSE;
    out->QuadPart = 1000000000LL;
    return TRUE;
}
inline BOOL QueryPerformanceCounter(LARGE_INTEGER* out) {
    if (!out) return FALSE;
    using namespace std::chrono;
    out->QuadPart = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
    return TRUE;
}

inline void Sleep(DWORD ms) { usleep(static_cast<useconds_t>(ms) * 1000u); }
inline BOOL SwitchToThread() { return sched_yield() == 0 ? TRUE : FALSE; }
inline void YieldProcessor() { _mm_pause(); }

inline LONG InterlockedIncrement(volatile LONG* p) { return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST); }
inline LONG InterlockedDecrement(volatile LONG* p) { return __atomic_sub_fetch(p, 1, __ATOMIC_SEQ_CST); }
inline LONG InterlockedCompareExchange(volatile LONG* p, LONG put, LONG want) {
    return __sync_val_compare_and_swap(p, want, put);
}
inline LONG64 InterlockedExchange64(volatile LONG64* p, LONG64 val) {
    return __atomic_exchange_n(p, val, __ATOMIC_SEQ_CST);
}
inline void* InterlockedExchangePointer(void* volatile* p, void* val) {
    return __atomic_exchange_n(p, val, __ATOMIC_SEQ_CST);
}

inline HANDLE GetCurrentProcess() { return reinterpret_cast<HANDLE>(static_cast<intptr_t>(-1)); }
inline DWORD  GetCurrentProcessId() { return static_cast<DWORD>(getpid()); }
inline DWORD  GetCurrentThreadId() { return static_cast<DWORD>(reinterpret_cast<uintptr_t>(pthread_self())); }
inline BOOL   DisableThreadLibraryCalls(HMODULE) { return TRUE; }
inline void   OutputDebugStringA(const char*) {}
inline BOOL   FlushInstructionCache(HANDLE, LPCVOID p, size_t n) {
    if (p && n > 0) __builtin___clear_cache(const_cast<char*>(static_cast<const char*>(p)),
                                            const_cast<char*>(static_cast<const char*>(p)) + n);
    return TRUE;
}

// ---- Environment variables ----
inline DWORD GetEnvironmentVariableA(LPCSTR name, LPSTR buf, DWORD cap) {
    if (!name) return 0;
    const char* v = std::getenv(name);
    if (!v) return 0;
    const size_t len = std::strlen(v);
    if (!buf || cap == 0) return static_cast<DWORD>(len + 1);
    const size_t n = len < static_cast<size_t>(cap - 1) ? len : static_cast<size_t>(cap - 1);
    std::memcpy(buf, v, n);
    buf[n] = '\0';
    return static_cast<DWORD>(n);
}
inline BOOL SetEnvironmentVariableA(LPCSTR name, LPCSTR val) {
    if (!name) return FALSE;
    if (!val) return unsetenv(name) == 0 ? TRUE : FALSE;
    return setenv(name, val, 1) == 0 ? TRUE : FALSE;
}

// ---- UTF-8 <-> wchar_t conversion ----
inline int MultiByteToWideChar(UINT, DWORD, LPCSTR src, int srcLen, LPWSTR dst, int dstCap) {
    if (!src) return 0;
    const size_t len = (srcLen < 0) ? (std::strlen(src) + 1) : static_cast<size_t>(srcLen);
    std::wstring out;
    out.reserve(len);
    size_t i = 0;
    while (i < len) {
        const uint8_t c = static_cast<uint8_t>(src[i]);
        uint32_t cp = c;
        if (c < 0x80u) {
            ++i;
        } else if ((c & 0xE0u) == 0xC0u && i + 1 < len) {
            cp = ((c & 0x1Fu) << 6) | (static_cast<uint8_t>(src[i + 1]) & 0x3Fu);
            i += 2;
        } else if ((c & 0xF0u) == 0xE0u && i + 2 < len) {
            cp = ((c & 0x0Fu) << 12) | ((static_cast<uint8_t>(src[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(src[i + 2]) & 0x3Fu);
            i += 3;
        } else if ((c & 0xF8u) == 0xF0u && i + 3 < len) {
            cp = ((c & 0x07u) << 18) | ((static_cast<uint8_t>(src[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<uint8_t>(src[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(src[i + 3]) & 0x3Fu);
            i += 4;
        } else {
            ++i;
        }
        out.push_back(static_cast<wchar_t>(cp));
    }
    if (!dst || dstCap == 0) return static_cast<int>(out.size());
    const int n = static_cast<int>(out.size()) < dstCap ? static_cast<int>(out.size()) : dstCap;
    std::memcpy(dst, out.data(), static_cast<size_t>(n) * sizeof(wchar_t));
    return n;
}

inline int WideCharToMultiByte(UINT, DWORD, LPCWSTR src, int srcLen, LPSTR dst, int dstCap, LPCSTR, BOOL*) {
    if (!src) return 0;
    const size_t len = (srcLen < 0) ? (std::wcslen(src) + 1) : static_cast<size_t>(srcLen);
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        const uint32_t cp = static_cast<uint32_t>(src[i]);
        if (cp < 0x80u) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    if (!dst || dstCap == 0) return static_cast<int>(out.size());
    const int n = static_cast<int>(out.size()) < dstCap ? static_cast<int>(out.size()) : dstCap;
    std::memcpy(dst, out.data(), static_cast<size_t>(n));
    return n;
}

// ---- Filesystem shims (automatically normalizing '\' -> '/') ----
inline DWORD GetFileAttributesA(LPCSTR path) {
    if (!path || !*path) return INVALID_FILE_ATTRIBUTES;
    const std::string np = ostim::pv::normPath(path);
    struct stat st {};
    if (stat(np.c_str(), &st) != 0) return INVALID_FILE_ATTRIBUTES;
    return S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
}
inline DWORD GetFileAttributesW(LPCWSTR path) {
    if (!path) return INVALID_FILE_ATTRIBUTES;
    char buf[MAX_PATH];
    const int n = WideCharToMultiByte(CP_UTF8, 0, path, -1, buf, MAX_PATH, nullptr, nullptr);
    if (n <= 0) return INVALID_FILE_ATTRIBUTES;
    return GetFileAttributesA(buf);
}
inline BOOL CreateDirectoryA(LPCSTR path, void*) {
    if (!path || !*path) return FALSE;
    const std::string np = ostim::pv::normPath(path);
    return (mkdir(np.c_str(), 0755) == 0) ? TRUE : FALSE;
}
inline BOOL CreateDirectoryW(LPCWSTR path, void*) {
    if (!path) return FALSE;
    char buf[MAX_PATH];
    if (WideCharToMultiByte(CP_UTF8, 0, path, -1, buf, MAX_PATH, nullptr, nullptr) <= 0) return FALSE;
    return CreateDirectoryA(buf, nullptr);
}
inline BOOL MoveFileExA(LPCSTR src, LPCSTR dst, DWORD) {
    if (!src || !dst) return FALSE;
    const std::string ns = ostim::pv::normPath(src);
    const std::string nd = ostim::pv::normPath(dst);
    return (std::rename(ns.c_str(), nd.c_str()) == 0) ? TRUE : FALSE;
}
inline BOOL DeleteFileA(LPCSTR path) {
    if (!path) return FALSE;
    const std::string np = ostim::pv::normPath(path);
    return (unlink(np.c_str()) == 0) ? TRUE : FALSE;
}

struct PvFindHandle {
    DIR*        dir = nullptr;
    std::string dirPath;
    std::string mask;
};

inline bool pvFindNextInternal(PvFindHandle* fh, std::string& outName, DWORD& outAttr) {
    if (!fh || !fh->dir) return false;
    while (struct dirent* ent = readdir(fh->dir)) {
        const char* name = ent->d_name;
        if (fnmatch(fh->mask.c_str(), name, FNM_CASEFOLD) != 0) continue;
        outName = name;
        struct stat st {};
        const std::string full = fh->dirPath + "/" + name;
        if (stat(full.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            outAttr = FILE_ATTRIBUTE_DIRECTORY;
        } else {
            outAttr = FILE_ATTRIBUTE_NORMAL;
        }
        return true;
    }
    return false;
}

inline HANDLE FindFirstFileA(LPCSTR pattern, WIN32_FIND_DATAA* fd) {
    if (!pattern || !fd) return INVALID_HANDLE_VALUE;
    const std::string np = ostim::pv::normPath(pattern);
    const size_t slash = np.find_last_of('/');
    const std::string dir  = (slash == std::string::npos) ? "." : np.substr(0, slash);
    const std::string mask = (slash == std::string::npos) ? np  : np.substr(slash + 1);
    DIR* d = opendir(dir.c_str());
    if (!d) return INVALID_HANDLE_VALUE;
    auto* fh = new PvFindHandle{d, dir, mask};
    std::string name;
    DWORD attr = 0;
    if (!pvFindNextInternal(fh, name, attr)) {
        closedir(d);
        delete fh;
        return INVALID_HANDLE_VALUE;
    }
    fd->dwFileAttributes = attr;
    std::snprintf(fd->cFileName, sizeof(fd->cFileName), "%s", name.c_str());
    return reinterpret_cast<HANDLE>(fh);
}

inline BOOL FindNextFileA(HANDLE h, WIN32_FIND_DATAA* fd) {
    if (!h || h == INVALID_HANDLE_VALUE || !fd) return FALSE;
    auto* fh = reinterpret_cast<PvFindHandle*>(h);
    std::string name;
    DWORD attr = 0;
    if (!pvFindNextInternal(fh, name, attr)) return FALSE;
    fd->dwFileAttributes = attr;
    std::snprintf(fd->cFileName, sizeof(fd->cFileName), "%s", name.c_str());
    return TRUE;
}

inline HANDLE FindFirstFileW(LPCWSTR pattern, WIN32_FIND_DATAW* fd) {
    if (!pattern || !fd) return INVALID_HANDLE_VALUE;
    char pbuf[MAX_PATH];
    if (WideCharToMultiByte(CP_UTF8, 0, pattern, -1, pbuf, MAX_PATH, nullptr, nullptr) <= 0)
        return INVALID_HANDLE_VALUE;
    WIN32_FIND_DATAA fda{};
    HANDLE h = FindFirstFileA(pbuf, &fda);
    if (h == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
    fd->dwFileAttributes = fda.dwFileAttributes;
    MultiByteToWideChar(CP_UTF8, 0, fda.cFileName, -1, fd->cFileName, MAX_PATH);
    return h;
}

inline BOOL FindNextFileW(HANDLE h, WIN32_FIND_DATAW* fd) {
    if (!fd) return FALSE;
    WIN32_FIND_DATAA fda{};
    if (!FindNextFileA(h, &fda)) return FALSE;
    fd->dwFileAttributes = fda.dwFileAttributes;
    MultiByteToWideChar(CP_UTF8, 0, fda.cFileName, -1, fd->cFileName, MAX_PATH);
    return TRUE;
}

inline BOOL FindClose(HANDLE h) {
    if (!h || h == INVALID_HANDLE_VALUE) return FALSE;
    auto* fh = reinterpret_cast<PvFindHandle*>(h);
    if (fh->dir) closedir(fh->dir);
    delete fh;
    return TRUE;
}

// ---- Module / Window / Input / Memory shims (implemented in pengvin_host.cpp) ----
HMODULE GetModuleHandleW(LPCWSTR name);
HMODULE GetModuleHandleA(LPCSTR name);
DWORD   GetModuleFileNameW(HMODULE hMod, LPWSTR buf, DWORD cap);
DWORD   GetModuleFileNameA(HMODULE hMod, LPSTR buf, DWORD cap);
FARPROC GetProcAddress(HMODULE hMod, LPCSTR name);
HMODULE LoadLibraryW(LPCWSTR name);

SHORT   GetAsyncKeyState(int vk);
SHORT   GetKeyState(int vk);
BOOL    GetCursorPos(POINT* pt);
HWND    GetForegroundWindow();
DWORD   GetWindowThreadProcessId(HWND hwnd, DWORD* outPid);
int     GetSystemMetrics(int index);
LANGID  GetUserDefaultUILanguage();

size_t  VirtualQuery(LPCVOID addr, MEMORY_BASIC_INFORMATION* out, size_t len);
BOOL    VirtualProtect(LPVOID addr, size_t len, DWORD newProt, DWORD* oldProt);
