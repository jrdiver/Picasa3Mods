#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <objbase.h>
#include <dshow.h>
#include <cstdio>
#include <cwchar>

namespace {
    const CLSID CLSID_LAVSplitterSource =
        { 0xB98D13E7, 0x55DB, 0x4385, { 0xA3, 0x3D, 0x09, 0xFD, 0x1B, 0xA2, 0x63, 0x38 } };
    const CLSID CLSID_LAVVideoDecoder =
        { 0xEE30215D, 0x164F, 0x4A92, { 0xA4, 0xEB, 0x9D, 0x4C, 0x13, 0x39, 0x0F, 0x9F } };
    const CLSID CLSID_LAVAudioDecoder =
        { 0xE8E73B6B, 0x4CB3, 0x44A4, { 0xBE, 0x99, 0x4F, 0x7B, 0xCB, 0x96, 0xE4, 0x91 } };

    using FnDllGetClassObj = HRESULT (STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);

    bool ProbeLavFilter(const wchar_t* exeDir, const wchar_t* manifestPath,
                        const wchar_t* axName, REFCLSID clsid) {
        wchar_t axPath[MAX_PATH] = {};
        swprintf_s(axPath, L"%slav\\%s", exeDir, axName);

        ACTCTXW actx = {};
        actx.cbSize = sizeof(actx);
        actx.lpSource = manifestPath;
        HANDLE hActCtx = CreateActCtxW(&actx);
        ULONG_PTR cookie = 0;
        bool active = false;
        if (hActCtx != INVALID_HANDLE_VALUE) {
            active = (ActivateActCtx(hActCtx, &cookie) != FALSE);
        }

        HMODULE hMod = LoadLibraryExW(axPath, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        DWORD loadErr = hMod ? 0 : GetLastError();

        if (active) DeactivateActCtx(0, cookie);
        if (hActCtx != INVALID_HANDLE_VALUE) ReleaseActCtx(hActCtx);

        if (!hMod) {
            std::wprintf(L"FAIL: LoadLibraryExW(%s) err=%lu\n", axPath, loadErr);
            return false;
        }

        auto getClassObj = reinterpret_cast<FnDllGetClassObj>(GetProcAddress(hMod, "DllGetClassObject"));
        if (!getClassObj) {
            std::wprintf(L"FAIL: DllGetClassObject missing in %s\n", axName);
            return false;
        }

        IClassFactory* pFactory = nullptr;
        HRESULT hr = getClassObj(clsid, IID_IClassFactory, reinterpret_cast<void**>(&pFactory));
        if (FAILED(hr) || !pFactory) {
            std::wprintf(L"FAIL: DllGetClassObject(%s) hr=0x%08X\n", axName, static_cast<unsigned>(hr));
            return false;
        }

        IBaseFilter* pFilter = nullptr;
        hr = pFactory->CreateInstance(nullptr, IID_IBaseFilter, reinterpret_cast<void**>(&pFilter));
        pFactory->Release();
        if (FAILED(hr) || !pFilter) {
            std::wprintf(L"FAIL: CreateInstance(%s) hr=0x%08X\n", axName, static_cast<unsigned>(hr));
            return false;
        }

        std::wprintf(L"OK: Instantiated %s -> IBaseFilter @ %p\n", axName, static_cast<void*>(pFilter));
        pFilter->Release();
        return true;
    }
} // namespace

int main() {
    std::printf("=== PicasaVideoMod smoke_test (x86) ===\n");

    // 1. Verify local winmm.dll proxy is loaded
    HMODULE hWinmm = GetModuleHandleW(L"winmm.dll");
    if (!hWinmm) {
        std::printf("FAIL: winmm.dll not loaded\n");
        return 1;
    }
    wchar_t winmmPath[MAX_PATH] = {};
    GetModuleFileNameW(hWinmm, winmmPath, MAX_PATH);
    std::wprintf(L"Loaded winmm.dll from: %s\n", winmmPath);

    // 2. Verify winmm.dll forwarding works without recursion or crash
    MMRESULT r1 = timeBeginPeriod(1);
    DWORD t1 = timeGetTime();
    Sleep(15);
    DWORD t2 = timeGetTime();
    MMRESULT r2 = timeEndPeriod(1);
    std::printf("timeBeginPeriod=%u, timeEndPeriod=%u, t1=%lu, t2=%lu (delta=%lu ms)\n",
        r1, r2, static_cast<unsigned long>(t1), static_cast<unsigned long>(t2),
        static_cast<unsigned long>(t2 - t1));
    if (r1 != TIMERR_NOERROR || r2 != TIMERR_NOERROR || t2 < t1) {
        std::printf("FAIL: winmm timer forwarding check failed\n");
        return 2;
    }

    // 3. Verify COM + DirectShow FilterGraph creation works cleanly
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) {
        std::printf("FAIL: CoInitializeEx hr=0x%08X\n", static_cast<unsigned>(hr));
        return 3;
    }

    IGraphBuilder* pGraph = nullptr;
    hr = CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER,
        IID_IGraphBuilder, reinterpret_cast<void**>(&pGraph));
    if (FAILED(hr) || !pGraph) {
        std::printf("FAIL: CoCreateInstance(CLSID_FilterGraph) hr=0x%08X\n", static_cast<unsigned>(hr));
        CoUninitialize();
        return 4;
    }
    std::printf("Created CLSID_FilterGraph / IGraphBuilder @ %p\n", static_cast<void*>(pGraph));

    ICaptureGraphBuilder2* pCap = nullptr;
    hr = CoCreateInstance(CLSID_CaptureGraphBuilder2, nullptr, CLSCTX_INPROC_SERVER,
        IID_ICaptureGraphBuilder2, reinterpret_cast<void**>(&pCap));
    if (FAILED(hr) || !pCap) {
        std::printf("FAIL: CoCreateInstance(CLSID_CaptureGraphBuilder2) hr=0x%08X\n", static_cast<unsigned>(hr));
        pGraph->Release();
        CoUninitialize();
        return 4;
    }
    std::printf("Created CLSID_CaptureGraphBuilder2 @ %p\n", static_cast<void*>(pCap));
    pCap->Release();

    // 4. If portable LAV is present next to smoke_test.exe, probe both hook path and direct COM creation
    wchar_t exeDir[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exeDir, MAX_PATH);
    wchar_t* slash = wcsrchr(exeDir, L'\\');
    if (slash) slash[1] = L'\0';

    wchar_t lavSplitterPath[MAX_PATH] = {};
    swprintf_s(lavSplitterPath, L"%slav\\LAVSplitter.ax", exeDir);
    if (GetFileAttributesW(lavSplitterPath) != INVALID_FILE_ATTRIBUTES) {
        std::printf("Portable LAV detected - probing AddSourceFilter hook and direct COM creation...\n");
        IBaseFilter* pSrc = nullptr;
        HRESULT probeHr = pGraph->AddSourceFilter(L"nonexistent_probe.mp4", L"Source", &pSrc);
        std::printf("Probe AddSourceFilter(\"nonexistent_probe.mp4\") returned hr=0x%08X\n",
            static_cast<unsigned>(probeHr));
        if (pSrc) pSrc->Release();

        wchar_t manifestPath[MAX_PATH] = {};
        swprintf_s(manifestPath, L"%slav\\LAVFilters.Dependencies.manifest", exeDir);
        bool ok = true;
        ok &= ProbeLavFilter(exeDir, manifestPath, L"LAVSplitter.ax", CLSID_LAVSplitterSource);
        ok &= ProbeLavFilter(exeDir, manifestPath, L"LAVVideo.ax",    CLSID_LAVVideoDecoder);
        ok &= ProbeLavFilter(exeDir, manifestPath, L"LAVAudio.ax",    CLSID_LAVAudioDecoder);
        if (!ok) {
            pGraph->Release();
            CoUninitialize();
            return 5;
        }
    } else {
        std::printf("Portable LAV not present in build\\lav\\ - skipping LAV probe.\n");
    }

    // 5. If version.dll proxy shim is present next to smoke_test.exe, verify forwarding works cleanly
    wchar_t verProxyPath[MAX_PATH] = {};
    swprintf_s(verProxyPath, L"%sversion.dll", exeDir);
    if (GetFileAttributesW(verProxyPath) != INVALID_FILE_ATTRIBUTES) {
        HMODULE hVer = LoadLibraryW(verProxyPath);
        if (!hVer) {
            std::printf("FAIL: LoadLibraryW(version.dll) err=%lu\n", GetLastError());
            pGraph->Release();
            CoUninitialize();
            return 6;
        }
        using FnGetFileVersionInfoSizeW = DWORD (WINAPI*)(LPCWSTR, LPDWORD);
        auto fnVerSize = reinterpret_cast<FnGetFileVersionInfoSizeW>(
            GetProcAddress(hVer, "GetFileVersionInfoSizeW"));
        if (!fnVerSize) {
            std::printf("FAIL: GetFileVersionInfoSizeW missing in version.dll\n");
            FreeLibrary(hVer);
            pGraph->Release();
            CoUninitialize();
            return 6;
        }
        DWORD dummyHandle = 0;
        DWORD verSize = fnVerSize(L"kernel32.dll", &dummyHandle);
        std::printf("version.dll forwarding OK: GetFileVersionInfoSizeW(kernel32.dll)=%lu bytes\n",
            static_cast<unsigned long>(verSize));
        FreeLibrary(hVer);
        if (verSize == 0) {
            std::printf("FAIL: GetFileVersionInfoSizeW(kernel32.dll) returned 0\n");
            pGraph->Release();
            CoUninitialize();
            return 6;
        }
    } else {
        std::printf("version.dll not present in build\\ - skipping version proxy probe.\n");
    }

    pGraph->Release();
    CoUninitialize();

    std::printf("PASS: All smoke tests succeeded.\n");
    return 0;
}
