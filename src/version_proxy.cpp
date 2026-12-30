#define WIN32_LEAN_AND_MEAN
#include <windows.h>

extern "C" __declspec(dllimport) DWORD WINAPI timeGetTime(void);

namespace {
    HMODULE g_realVersion = nullptr;
    FARPROC g_verProcs[17] = {};
    volatile void* g_keepWinmmImport = nullptr;

    struct ExportEntry {
        const char* name;
        WORD ordinal;
    };

    const ExportEntry kExports[17] = {
        { "GetFileVersionInfoA",        1 },
        { "GetFileVersionInfoByHandle", 2 },
        { "GetFileVersionInfoExA",      3 },
        { "GetFileVersionInfoExW",      4 },
        { "GetFileVersionInfoSizeA",    5 },
        { "GetFileVersionInfoSizeExA",  6 },
        { "GetFileVersionInfoSizeExW",  7 },
        { "GetFileVersionInfoSizeW",    8 },
        { "GetFileVersionInfoW",        9 },
        { "VerFindFileA",              10 },
        { "VerFindFileW",              11 },
        { "VerInstallFileA",           12 },
        { "VerInstallFileW",           13 },
        { "VerLanguageNameA",          14 },
        { "VerLanguageNameW",          15 },
        { "VerQueryValueA",            16 },
        { "VerQueryValueW",            17 },
    };

    bool InitRealVersion() {
        if (g_realVersion) return true;
        wchar_t sysDir[MAX_PATH] = {};
        UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);
        if (len == 0 || len >= MAX_PATH - 16) return false;
        wcscat_s(sysDir, L"\\version.dll");
        g_realVersion = LoadLibraryW(sysDir);
        if (!g_realVersion) return false;

        for (size_t i = 0; i < 17; ++i) {
            FARPROC proc = GetProcAddress(g_realVersion, kExports[i].name);
            if (!proc) {
                proc = GetProcAddress(g_realVersion, MAKEINTRESOURCEA(kExports[i].ordinal));
            }
            g_verProcs[i] = proc;
        }
        return true;
    }
} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        // Take address only (do not invoke under loader lock) so the Windows loader
        // pulls in local winmm.dll via the IAT before PicasaPhotoViewer.exe runs WinMain.
        g_keepWinmmImport = reinterpret_cast<void*>(&timeGetTime);
        if (!InitRealVersion()) {
            return FALSE;
        }
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        if (g_realVersion && lpReserved == nullptr) {
            FreeLibrary(g_realVersion);
            g_realVersion = nullptr;
        }
    }
    return TRUE;
}

extern "C" __declspec(naked) void Proxy_GetFileVersionInfoA()        { __asm { jmp dword ptr [g_verProcs + 0] } }
extern "C" __declspec(naked) void Proxy_GetFileVersionInfoByHandle() { __asm { jmp dword ptr [g_verProcs + 4] } }
extern "C" __declspec(naked) void Proxy_GetFileVersionInfoExA()      { __asm { jmp dword ptr [g_verProcs + 8] } }
extern "C" __declspec(naked) void Proxy_GetFileVersionInfoExW()      { __asm { jmp dword ptr [g_verProcs + 12] } }
extern "C" __declspec(naked) void Proxy_GetFileVersionInfoSizeA()    { __asm { jmp dword ptr [g_verProcs + 16] } }
extern "C" __declspec(naked) void Proxy_GetFileVersionInfoSizeExA()  { __asm { jmp dword ptr [g_verProcs + 20] } }
extern "C" __declspec(naked) void Proxy_GetFileVersionInfoSizeExW()  { __asm { jmp dword ptr [g_verProcs + 24] } }
extern "C" __declspec(naked) void Proxy_GetFileVersionInfoSizeW()    { __asm { jmp dword ptr [g_verProcs + 28] } }
extern "C" __declspec(naked) void Proxy_GetFileVersionInfoW()        { __asm { jmp dword ptr [g_verProcs + 32] } }
extern "C" __declspec(naked) void Proxy_VerFindFileA()               { __asm { jmp dword ptr [g_verProcs + 36] } }
extern "C" __declspec(naked) void Proxy_VerFindFileW()               { __asm { jmp dword ptr [g_verProcs + 40] } }
extern "C" __declspec(naked) void Proxy_VerInstallFileA()            { __asm { jmp dword ptr [g_verProcs + 44] } }
extern "C" __declspec(naked) void Proxy_VerInstallFileW()            { __asm { jmp dword ptr [g_verProcs + 48] } }
extern "C" __declspec(naked) void Proxy_VerLanguageNameA()           { __asm { jmp dword ptr [g_verProcs + 52] } }
extern "C" __declspec(naked) void Proxy_VerLanguageNameW()           { __asm { jmp dword ptr [g_verProcs + 56] } }
extern "C" __declspec(naked) void Proxy_VerQueryValueA()             { __asm { jmp dword ptr [g_verProcs + 60] } }
extern "C" __declspec(naked) void Proxy_VerQueryValueW()             { __asm { jmp dword ptr [g_verProcs + 64] } }
