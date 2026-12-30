#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cwchar>
#include "MinHook.h"
#include "winmm_proxy.h"
#include "log.h"
#include "picasa_video_hooks.h"
#include "picasa_raw_hook.h"
#include "dshow_lav_hook.h"
#include "mod_options_ui.h"

namespace {
    bool g_hooksInstalled = false;

    const wchar_t* GetExeBasename(wchar_t* buf, DWORD bufCount) {
        DWORD len = GetModuleFileNameW(nullptr, buf, bufCount);
        if (len == 0 || len >= bufCount) return L"";
        const wchar_t* slash = wcsrchr(buf, L'\\');
        return slash ? (slash + 1) : buf;
    }
} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);

        if (!WinmmProxy_Init()) {
            return FALSE;
        }

        wchar_t exePath[MAX_PATH] = {};
        const wchar_t* exeName = GetExeBasename(exePath, MAX_PATH);
        bool isPicasa = (_wcsicmp(exeName, L"Picasa3.exe") == 0);
        bool isMovieThumb = (_wcsicmp(exeName, L"MovieThumb.exe") == 0);
        bool isPhotoViewer = (_wcsicmp(exeName, L"PicasaPhotoViewer.exe") == 0);
        wchar_t forceEnv[8] = {};
        bool forceDshowHook = (GetEnvironmentVariableW(L"PICASAVIDEOMOD_FORCE_DSHOW_HOOK", forceEnv, 8) > 0 && forceEnv[0] == L'1');

        if (isPicasa || isMovieThumb || isPhotoViewer || forceDshowHook) {
            LogInit(exeName);
            MH_STATUS mh = MH_Initialize();
            if (mh != MH_OK) {
                LogPrintf("ERROR: MH_Initialize failed: %s", MH_StatusToString(mh));
            } else {
                if (isPicasa) {
                    InstallPicasaVideoHooks();
                    InstallModOptionsUi();
                }
                if (isPhotoViewer) {
                    InstallPhotoViewerRawHooks(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)));
                } else {
                    InstallDirectShowLavHook();
                }
                MH_STATUS en = MH_EnableHook(MH_ALL_HOOKS);
                if (en != MH_OK) {
                    LogPrintf("ERROR: MH_EnableHook(MH_ALL_HOOKS) failed: %s", MH_StatusToString(en));
                } else {
                    g_hooksInstalled = true;
                    LogPrintf("Hooks enabled for %ls%s", exeName, forceDshowHook ? " (forced test mode)" : "");
                }
            }
        }
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        if (g_hooksInstalled && lpReserved == nullptr) {
            ShutdownModOptionsUi();
            ShutdownPicasaRawHelper();
            MH_DisableHook(MH_ALL_HOOKS);
            MH_Uninitialize();
            LogShutdown();
            g_hooksInstalled = false;
        }
        WinmmProxy_Shutdown();
    }
    return TRUE;
}
