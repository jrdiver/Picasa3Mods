#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <dshow.h>
#include <dvdmedia.h>
#include <mmreg.h>
#include <cstdio>
#include <cstring>
#include "MinHook.h"
#include "LAVSplitterSettings.h"
#include "LAVVideoSettings.h"
#include "LAVAudioSettings.h"
#include "dshow_lav_hook.h"
#include "log.h"

namespace {
    // Standard LAV Filters CLSIDs (32-bit x86)
    // LAV Splitter Source: {B98D13E7-55DB-4385-A33D-09FD1BA26338}
    const CLSID CLSID_LAVSplitterSource =
        { 0xB98D13E7, 0x55DB, 0x4385, { 0xA3, 0x3D, 0x09, 0xFD, 0x1B, 0xA2, 0x63, 0x38 } };
    // LAV Video Decoder: {EE30215D-164F-4A92-A4EB-9D4C13390F9F}
    const CLSID CLSID_LAVVideoDecoder =
        { 0xEE30215D, 0x164F, 0x4A92, { 0xA4, 0xEB, 0x9D, 0x4C, 0x13, 0x39, 0x0F, 0x9F } };
    // LAV Audio Decoder: {E8E73B6B-4CB3-44A4-BE99-4F7BCB96E491}
    const CLSID CLSID_LAVAudioDecoder =
        { 0xE8E73B6B, 0x4CB3, 0x44A4, { 0xBE, 0x99, 0x4F, 0x7B, 0xCB, 0x96, 0xE4, 0x91 } };

    using FnCoCreateInstance = HRESULT (WINAPI*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
    using FnRender           = HRESULT (STDMETHODCALLTYPE*)(IGraphBuilder*, IPin*);
    using FnRenderFile       = HRESULT (STDMETHODCALLTYPE*)(IGraphBuilder*, LPCWSTR, LPCWSTR);
    using FnAddSourceFilter  = HRESULT (STDMETHODCALLTYPE*)(IGraphBuilder*, LPCWSTR, LPCWSTR, IBaseFilter**);
    using FnRenderStream     = HRESULT (STDMETHODCALLTYPE*)(ICaptureGraphBuilder2*, const GUID*, const GUID*, IUnknown*, IBaseFilter*, IBaseFilter*);
    using FnMediaRun         = HRESULT (STDMETHODCALLTYPE*)(IMediaControl*);
    using FnGetEvent         = HRESULT (STDMETHODCALLTYPE*)(IMediaEvent*, long*, LONG_PTR*, LONG_PTR*, long);
    using FnGetCurrentPos    = HRESULT (STDMETHODCALLTYPE*)(IMediaSeeking*, LONGLONG*);
    using FnDllGetClassObj   = HRESULT (STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);

    FnCoCreateInstance g_origCoCreateInstance = nullptr;
    FnRender           g_origRender           = nullptr;
    FnRenderFile       g_origRenderFile       = nullptr;
    FnAddSourceFilter  g_origAddSourceFilter  = nullptr;
    FnRenderStream     g_origRenderStream     = nullptr;
    FnMediaRun         g_origMediaRun         = nullptr;
    FnGetEvent         g_origGetEvent         = nullptr;
    FnGetCurrentPos    g_origGetCurrentPos    = nullptr;

    INIT_ONCE g_graphHookOnce        = INIT_ONCE_STATIC_INIT;
    INIT_ONCE g_captureGraphHookOnce = INIT_ONCE_STATIC_INIT;
    INIT_ONCE g_mediaCtrlHookOnce    = INIT_ONCE_STATIC_INIT;
    INIT_ONCE g_mediaEventHookOnce   = INIT_ONCE_STATIC_INIT;
    INIT_ONCE g_mediaSeekHookOnce    = INIT_ONCE_STATIC_INIT;

    __declspec(thread) bool t_inRender = false;

    struct LavModule {
        const wchar_t* fileName;
        HMODULE hMod;
        FnDllGetClassObj getClassObj;
        bool tried;
    };

    CRITICAL_SECTION g_lavCs;
    bool g_lavCsInit = false;
    LavModule g_lavSplitter = { L"LAVSplitter.ax", nullptr, nullptr, false };
    LavModule g_lavVideo    = { L"LAVVideo.ax",    nullptr, nullptr, false };
    LavModule g_lavAudio    = { L"LAVAudio.ax",    nullptr, nullptr, false };

    void EnsureLavCs() {
        static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
        InitOnceExecuteOnce(&once, [](PINIT_ONCE, PVOID, PVOID*) -> BOOL {
            InitializeCriticalSection(&g_lavCs);
            g_lavCsInit = true;
            return TRUE;
        }, nullptr, nullptr);
    }

    bool BuildLavPath(const wchar_t* fileName, wchar_t* outPath, size_t outCount) {
        wchar_t exePath[MAX_PATH] = {};
        DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        if (len == 0 || len >= MAX_PATH) return false;
        wchar_t* slash = wcsrchr(exePath, L'\\');
        if (!slash) return false;
        slash[1] = L'\0';

        // Prefer <exeDir>mods\lav\ layout, falling back to legacy <exeDir>lav (if present)
        wchar_t modCandidate[MAX_PATH] = {};
        if (swprintf_s(modCandidate, L"%smods\\lav\\%s", exePath, fileName) > 0) {
            DWORD fAttrs = GetFileAttributesW(modCandidate);
            if (fAttrs != INVALID_FILE_ATTRIBUTES && (fAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                return wcscpy_s(outPath, outCount, modCandidate) == 0;
            }
            wchar_t modDir[MAX_PATH] = {};
            if (swprintf_s(modDir, L"%smods\\lav", exePath) > 0) {
                DWORD dAttrs = GetFileAttributesW(modDir);
                if (dAttrs != INVALID_FILE_ATTRIBUTES && (dAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                    return wcscpy_s(outPath, outCount, modCandidate) == 0;
                }
            }
        }

        int n = swprintf_s(outPath, outCount, L"%slav\\%s", exePath, fileName);
        return n > 0;
    }

    bool PortableLavAvailable() {
        wchar_t path[MAX_PATH] = {};
        if (!BuildLavPath(L"LAVSplitter.ax", path, MAX_PATH)) return false;
        DWORD attrs = GetFileAttributesW(path);
        return (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0);
    }

    HRESULT CreatePrivateLavFilter(LavModule& mod, REFCLSID clsid, IBaseFilter** ppFilter) {
        if (!ppFilter) return E_POINTER;
        *ppFilter = nullptr;

        EnsureLavCs();
        EnterCriticalSection(&g_lavCs);
        if (!mod.tried) {
            mod.tried = true;
            wchar_t fullPath[MAX_PATH] = {};
            if (BuildLavPath(mod.fileName, fullPath, MAX_PATH)) {
                DWORD attrs = GetFileAttributesW(fullPath);
                if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                    wchar_t manifestPath[MAX_PATH] = {};
                    HANDLE hActCtx = INVALID_HANDLE_VALUE;
                    ULONG_PTR actCookie = 0;
                    bool actCtxActive = false;

                    if (BuildLavPath(L"LAVFilters.Dependencies.manifest", manifestPath, MAX_PATH)) {
                        DWORD mAttrs = GetFileAttributesW(manifestPath);
                        if (mAttrs != INVALID_FILE_ATTRIBUTES && (mAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                            ACTCTXW actx = {};
                            actx.cbSize = sizeof(actx);
                            actx.lpSource = manifestPath;
                            hActCtx = CreateActCtxW(&actx);
                            if (hActCtx != INVALID_HANDLE_VALUE) {
                                if (ActivateActCtx(hActCtx, &actCookie)) {
                                    actCtxActive = true;
                                } else {
                                    LogPrintfW(L"WARNING: ActivateActCtx(%s) failed (err=%lu)",
                                        manifestPath, GetLastError());
                                }
                            } else {
                                LogPrintfW(L"WARNING: CreateActCtxW(%s) failed (err=%lu)",
                                    manifestPath, GetLastError());
                            }
                        } else {
                            LogPrintfW(L"WARNING: Missing %s — re-run install.ps1 or copy LAVFilters.Dependencies.manifest into mods\\lav\\ (otherwise LoadLibrary fails with err=14001)",
                                manifestPath);
                        }
                    }

                    mod.hMod = LoadLibraryExW(fullPath, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
                    DWORD loadErr = mod.hMod ? 0 : GetLastError();

                    if (actCtxActive) {
                        DeactivateActCtx(0, actCookie);
                    }
                    if (hActCtx != INVALID_HANDLE_VALUE) {
                        ReleaseActCtx(hActCtx);
                    }

                    if (mod.hMod) {
                        mod.getClassObj = reinterpret_cast<FnDllGetClassObj>(
                            GetProcAddress(mod.hMod, "DllGetClassObject"));
                        LogPrintfW(L"Loaded portable LAV module: %s (GetClassObj=%p)",
                            fullPath, mod.getClassObj);
                    } else {
                        LogPrintfW(L"ERROR: Failed to load portable LAV module %s (err=%lu)",
                            fullPath, loadErr);
                    }
                } else {
                    LogVerbosePrintfW(L"Portable LAV module not present: %s", fullPath);
                }
            }
        }
        FnDllGetClassObj getClassObj = mod.getClassObj;
        LeaveCriticalSection(&g_lavCs);

        if (!getClassObj) {
            return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
        }

        IClassFactory* pFactory = nullptr;
        HRESULT hr = getClassObj(clsid, IID_IClassFactory, reinterpret_cast<void**>(&pFactory));
        if (FAILED(hr) || !pFactory) {
            LogPrintf("ERROR: DllGetClassObject failed hr=0x%08X", static_cast<unsigned>(hr));
            return FAILED(hr) ? hr : E_FAIL;
        }

        hr = pFactory->CreateInstance(nullptr, IID_IBaseFilter, reinterpret_cast<void**>(ppFilter));
        pFactory->Release();
        if (FAILED(hr) || !*ppFilter) {
            LogPrintf("ERROR: IClassFactory::CreateInstance failed hr=0x%08X", static_cast<unsigned>(hr));
            return FAILED(hr) ? hr : E_FAIL;
        }
        return S_OK;
    }

    void ConfigureLavSplitter(IBaseFilter* pSrc) {
        if (!pSrc) return;
        ILAVFSettings* pSet = nullptr;
        if (SUCCEEDED(pSrc->QueryInterface(__uuidof(ILAVFSettings), reinterpret_cast<void**>(&pSet))) && pSet) {
            pSet->SetRuntimeConfig(TRUE);
            pSet->SetSubtitleMode(LAVSubtitleMode_NoSubs);
            pSet->Release();
            LogVerbosePrintf("  -> Configured LAV Splitter (runtime mode, NoSubs)");
        }
    }

    void ConfigureLavAudio(IBaseFilter* pAud) {
        if (!pAud) return;
        ILAVAudioSettings* pSet = nullptr;
        if (SUCCEEDED(pAud->QueryInterface(__uuidof(ILAVAudioSettings), reinterpret_cast<void**>(&pSet))) && pSet) {
            pSet->SetRuntimeConfig(TRUE);
            pSet->SetOutputStandardLayout(TRUE);
            pSet->SetSampleFormat(SampleFormat_16, TRUE);
            pSet->SetSampleFormat(SampleFormat_24, FALSE);
            pSet->SetSampleFormat(SampleFormat_32, FALSE);
            pSet->SetSampleFormat(SampleFormat_U8, FALSE);
            pSet->SetSampleFormat(SampleFormat_FP32, FALSE);
            pSet->Release();
            LogVerbosePrintf("  -> Configured LAV Audio (runtime mode, 16-bit PCM only, std layout)");
        }
    }

    void ConfigureLavVideo(IBaseFilter* pVid, bool singleThreaded) {
        if (!pVid) return;
        ILAVVideoSettings* pSet = nullptr;
        if (SUCCEEDED(pVid->QueryInterface(__uuidof(ILAVVideoSettings), reinterpret_cast<void**>(&pSet))) && pSet) {
            pSet->SetRuntimeConfig(TRUE);
            pSet->SetHWAccel(HWAccel_None);
            if (singleThreaded) {
                pSet->SetNumThreads(1);
            }
            pSet->Release();
            LogVerbosePrintf("  -> Configured LAV Video (runtime mode, SW decode, threads=%s)",
                singleThreaded ? "1" : "auto");
        }
    }

    void TryAddDecoderFilter(IGraphBuilder* graph, LavModule& mod, REFCLSID clsid,
                             const wchar_t* label, bool offlineGraph, IBaseFilter** ppAdded) {
        if (ppAdded) *ppAdded = nullptr;
        IBaseFilter* pDec = nullptr;
        if (SUCCEEDED(CreatePrivateLavFilter(mod, clsid, &pDec)) && pDec) {
            if (IsEqualCLSID(clsid, CLSID_LAVAudioDecoder)) {
                ConfigureLavAudio(pDec);
            } else if (IsEqualCLSID(clsid, CLSID_LAVVideoDecoder)) {
                ConfigureLavVideo(pDec, offlineGraph);
            }
            HRESULT hr = graph->AddFilter(pDec, label);
            if (SUCCEEDED(hr)) {
                if (ppAdded) {
                    *ppAdded = pDec; // caller owns ref to optionally RemoveFilter on rollback
                } else {
                    pDec->Release();
                }
            } else {
                LogPrintfW(L"AddFilter(%s) failed hr=0x%08X", label, static_cast<unsigned>(hr));
                pDec->Release();
            }
        }
    }

    HRESULT STDMETHODCALLTYPE Hook_AddSourceFilter(
        IGraphBuilder* self,
        LPCWSTR fileName,
        LPCWSTR filterName,
        IBaseFilter** ppFilter) {

        LogVerbosePrintfW(L"IGraphBuilder::AddSourceFilter(\"%s\", \"%s\")",
            fileName ? fileName : L"(null)",
            filterName ? filterName : L"(null)");

        if (self && fileName && ppFilter && PortableLavAvailable()) {
            IBaseFilter* pLavSrc = nullptr;

            HRESULT hr = CreatePrivateLavFilter(g_lavSplitter, CLSID_LAVSplitterSource, &pLavSrc);
            if (SUCCEEDED(hr) && pLavSrc) {
                ConfigureLavSplitter(pLavSrc);
                IFileSourceFilter* pFileSrc = nullptr;
                hr = pLavSrc->QueryInterface(IID_IFileSourceFilter, reinterpret_cast<void**>(&pFileSrc));
                if (SUCCEEDED(hr) && pFileSrc) {
                    hr = pFileSrc->Load(fileName, nullptr);
                    pFileSrc->Release();
                    if (SUCCEEDED(hr)) {
                        hr = self->AddFilter(pLavSrc, filterName ? filterName : L"Source Filter");
                        if (SUCCEEDED(hr)) {
                            *ppFilter = pLavSrc; // transfer 1 ref to caller
                            LogVerbosePrintf("  -> Portable LAV Splitter Source succeeded (decoders deferred to RenderStream)");
                            return S_OK;
                        }
                    } else {
                        LogPrintf("  -> LAV IFileSourceFilter::Load failed hr=0x%08X; falling back",
                            static_cast<unsigned>(hr));
                    }
                }
                pLavSrc->Release();
            } else {
                LogPrintf("  -> CreatePrivateLavFilter(LAVSplitter) failed hr=0x%08X; falling back",
                    static_cast<unsigned>(hr));
            }
        }

        HRESULT hr = g_origAddSourceFilter(self, fileName, filterName, ppFilter);
        LogVerbosePrintf("  -> original AddSourceFilter returned hr=0x%08X", static_cast<unsigned>(hr));
        return hr;
    }

    HRESULT STDMETHODCALLTYPE Hook_RenderFile(
        IGraphBuilder* self,
        LPCWSTR fileName,
        LPCWSTR playList) {

        LogVerbosePrintfW(L"IGraphBuilder::RenderFile(\"%s\")", fileName ? fileName : L"(null)");

        if (self && fileName && PortableLavAvailable()) {
            IBaseFilter* pLavVid = nullptr;
            IBaseFilter* pLavAud = nullptr;
            IBaseFilter* pLavSrc = nullptr;

            TryAddDecoderFilter(self, g_lavVideo, CLSID_LAVVideoDecoder, L"LAV Video Decoder", false, &pLavVid);
            TryAddDecoderFilter(self, g_lavAudio, CLSID_LAVAudioDecoder, L"LAV Audio Decoder", false, &pLavAud);

            HRESULT hr = CreatePrivateLavFilter(g_lavSplitter, CLSID_LAVSplitterSource, &pLavSrc);
            if (SUCCEEDED(hr) && pLavSrc) {
                ConfigureLavSplitter(pLavSrc);
                IFileSourceFilter* pFileSrc = nullptr;
                hr = pLavSrc->QueryInterface(IID_IFileSourceFilter, reinterpret_cast<void**>(&pFileSrc));
                if (SUCCEEDED(hr) && pFileSrc) {
                    hr = pFileSrc->Load(fileName, nullptr);
                    pFileSrc->Release();
                    if (SUCCEEDED(hr)) {
                        hr = self->AddFilter(pLavSrc, L"LAV Splitter Source");
                        if (SUCCEEDED(hr)) {
                            IEnumPins* pEnum = nullptr;
                            int rendered = 0;
                            if (SUCCEEDED(pLavSrc->EnumPins(&pEnum)) && pEnum) {
                                IPin* pPin = nullptr;
                                while (pEnum->Next(1, &pPin, nullptr) == S_OK && pPin) {
                                    PIN_DIRECTION dir = PINDIR_INPUT;
                                    if (SUCCEEDED(pPin->QueryDirection(&dir)) && dir == PINDIR_OUTPUT) {
                                        HRESULT rhr = self->Render(pPin);
                                        LogVerbosePrintf("  -> Render output pin hr=0x%08X", static_cast<unsigned>(rhr));
                                        if (SUCCEEDED(rhr)) ++rendered;
                                    }
                                    pPin->Release();
                                }
                                pEnum->Release();
                            }
                            if (rendered > 0) {
                                pLavSrc->Release();
                                if (pLavVid) pLavVid->Release();
                                if (pLavAud) pLavAud->Release();
                                LogVerbosePrintf("  -> Portable LAV RenderFile succeeded (%d pins)", rendered);
                                return S_OK;
                            }
                            self->RemoveFilter(pLavSrc);
                        }
                    } else {
                        LogPrintf("  -> LAV IFileSourceFilter::Load failed hr=0x%08X; falling back",
                            static_cast<unsigned>(hr));
                    }
                }
                pLavSrc->Release();
            }

            if (pLavVid) { self->RemoveFilter(pLavVid); pLavVid->Release(); }
            if (pLavAud) { self->RemoveFilter(pLavAud); pLavAud->Release(); }
        }

        HRESULT hr = g_origRenderFile(self, fileName, playList);
        LogVerbosePrintf("  -> original RenderFile returned hr=0x%08X", static_cast<unsigned>(hr));
        return hr;
    }

    void DescribeSource(IUnknown* pSource, wchar_t* outBuf, size_t outCount);
    void EnsureLavDecodersInGraph(IGraphBuilder* graph, const GUID* pType, IUnknown* pSource);

    struct GraphHookCtx {
        void* renderFn;
        void* renderFileFn;
        void* addSourceFilterFn;
    };

    HRESULT STDMETHODCALLTYPE Hook_Render(IGraphBuilder* self, IPin* pPinOut) {
        if (!t_inRender && self && pPinOut && PortableLavAvailable()) {
            t_inRender = true;
            EnsureLavDecodersInGraph(self, nullptr, pPinOut);
            HRESULT hr = g_origRender(self, pPinOut);
            wchar_t pinDesc[256] = {};
            DescribeSource(pPinOut, pinDesc, 256);
            LogVerbosePrintfW(L"IGraphBuilder::Render(pin=%s) -> hr=0x%08X", pinDesc, static_cast<unsigned>(hr));
            t_inRender = false;
            return hr;
        }
        return g_origRender(self, pPinOut);
    }

    void FreeMediaTypeFields(AM_MEDIA_TYPE& mt) {
        if (mt.cbFormat != 0 && mt.pbFormat) {
            CoTaskMemFree(mt.pbFormat);
            mt.cbFormat = 0;
            mt.pbFormat = nullptr;
        }
        if (mt.pUnk) {
            mt.pUnk->Release();
            mt.pUnk = nullptr;
        }
    }

    void DumpFilterGraph(IMediaControl* pCtrl) {
        if (!pCtrl) return;
        IFilterGraph* pGraph = nullptr;
        if (FAILED(pCtrl->QueryInterface(IID_IFilterGraph, reinterpret_cast<void**>(&pGraph))) || !pGraph) {
            return;
        }

        LogPrintf("  [Graph] Topology dump for IMediaControl=%p:", static_cast<void*>(pCtrl));
        IEnumFilters* pEnumFilters = nullptr;
        if (SUCCEEDED(pGraph->EnumFilters(&pEnumFilters)) && pEnumFilters) {
            IBaseFilter* pFilter = nullptr;
            while (pEnumFilters->Next(1, &pFilter, nullptr) == S_OK && pFilter) {
                FILTER_INFO fi = {};
                if (SUCCEEDED(pFilter->QueryFilterInfo(&fi))) {
                    LogPrintfW(L"  [Graph] Filter: \"%s\"", fi.achName);
                    if (fi.pGraph) fi.pGraph->Release();
                } else {
                    wcscpy_s(fi.achName, L"(unknown)");
                }

                IEnumPins* pEnumPins = nullptr;
                if (SUCCEEDED(pFilter->EnumPins(&pEnumPins)) && pEnumPins) {
                    IPin* pPin = nullptr;
                    while (pEnumPins->Next(1, &pPin, nullptr) == S_OK && pPin) {
                        PIN_DIRECTION dir = PINDIR_INPUT;
                        if (SUCCEEDED(pPin->QueryDirection(&dir)) && dir == PINDIR_OUTPUT) {
                            IPin* pPeer = nullptr;
                            if (SUCCEEDED(pPin->ConnectedTo(&pPeer)) && pPeer) {
                                PIN_INFO piOut = {};
                                PIN_INFO piIn = {};
                                FILTER_INFO fiPeer = {};
                                if (SUCCEEDED(pPin->QueryPinInfo(&piOut))) {
                                    if (piOut.pFilter) piOut.pFilter->Release();
                                }
                                if (SUCCEEDED(pPeer->QueryPinInfo(&piIn))) {
                                    if (piIn.pFilter) {
                                        if (SUCCEEDED(piIn.pFilter->QueryFilterInfo(&fiPeer))) {
                                            if (fiPeer.pGraph) fiPeer.pGraph->Release();
                                        }
                                        piIn.pFilter->Release();
                                    }
                                }

                                AM_MEDIA_TYPE mt = {};
                                wchar_t mtInfo[256] = L"(no media type)";
                                if (SUCCEEDED(pPin->ConnectionMediaType(&mt))) {
                                    const wchar_t* major = L"Other";
                                    if (IsEqualGUID(mt.majortype, MEDIATYPE_Video)) major = L"Video";
                                    else if (IsEqualGUID(mt.majortype, MEDIATYPE_Audio)) major = L"Audio";
                                    wchar_t subStr[48] = {};
                                    StringFromGUID2(mt.subtype, subStr, 48);

                                    if (IsEqualGUID(mt.formattype, FORMAT_WaveFormatEx) && mt.pbFormat &&
                                        mt.cbFormat >= sizeof(WAVEFORMATEX)) {
                                        const auto* wfx = reinterpret_cast<const WAVEFORMATEX*>(mt.pbFormat);
                                        swprintf_s(mtInfo, L"major=%s sub=%s fmt=tag%u %uch %luHz %ubit",
                                            major, subStr, wfx->wFormatTag, wfx->nChannels,
                                            wfx->nSamplesPerSec, wfx->wBitsPerSample);
                                    } else if (IsEqualGUID(mt.formattype, FORMAT_VideoInfo) && mt.pbFormat &&
                                               mt.cbFormat >= sizeof(VIDEOINFOHEADER)) {
                                        const auto* vih = reinterpret_cast<const VIDEOINFOHEADER*>(mt.pbFormat);
                                        swprintf_s(mtInfo, L"major=%s sub=%s %ldx%ld %ubpp",
                                            major, subStr, vih->bmiHeader.biWidth,
                                            vih->bmiHeader.biHeight, vih->bmiHeader.biBitCount);
                                    } else if (IsEqualGUID(mt.formattype, FORMAT_VideoInfo2) && mt.pbFormat &&
                                               mt.cbFormat >= sizeof(VIDEOINFOHEADER2)) {
                                        const auto* vih2 = reinterpret_cast<const VIDEOINFOHEADER2*>(mt.pbFormat);
                                        swprintf_s(mtInfo, L"major=%s sub=%s %ldx%ld %ubpp (VIH2)",
                                            major, subStr, vih2->bmiHeader.biWidth,
                                            vih2->bmiHeader.biHeight, vih2->bmiHeader.biBitCount);
                                    } else {
                                        swprintf_s(mtInfo, L"major=%s sub=%s", major, subStr);
                                    }
                                    FreeMediaTypeFields(mt);
                                }

                                LogPrintfW(L"  [Graph]   %s[%s] -> %s[%s] (%s)",
                                    fi.achName, piOut.achName, fiPeer.achName, piIn.achName, mtInfo);
                                pPeer->Release();
                            }
                        }
                        pPin->Release();
                    }
                    pEnumPins->Release();
                }
                pFilter->Release();
            }
            pEnumFilters->Release();
        }
        pGraph->Release();
    }

    HRESULT STDMETHODCALLTYPE Hook_MediaRun(IMediaControl* self) {
        DumpFilterGraph(self);
        HRESULT hr = g_origMediaRun(self);
        LogPrintf("IMediaControl::Run(self=%p) -> hr=0x%08X",
            static_cast<void*>(self), static_cast<unsigned>(hr));
        return hr;
    }

    HRESULT STDMETHODCALLTYPE Hook_GetEvent(
        IMediaEvent* self,
        long* lEventCode,
        LONG_PTR* lParam1,
        LONG_PTR* lParam2,
        long msTimeout) {

        HRESULT hr = g_origGetEvent(self, lEventCode, lParam1, lParam2, msTimeout);
        if (SUCCEEDED(hr) && lEventCode) {
            LogPrintf("IMediaEvent::GetEvent -> code=0x%02lX p1=0x%p p2=0x%p",
                *lEventCode,
                reinterpret_cast<void*>(lParam1 ? *lParam1 : 0),
                reinterpret_cast<void*>(lParam2 ? *lParam2 : 0));
        }
        return hr;
    }

    BOOL CALLBACK InitMediaCtrlHookProc(PINIT_ONCE, PVOID param, PVOID*) {
        void* runFn = param;
        if (!runFn) return FALSE;
        MH_STATUS st = MH_CreateHook(runFn,
            reinterpret_cast<void*>(&Hook_MediaRun),
            reinterpret_cast<void**>(&g_origMediaRun));
        if (st == MH_OK) {
            MH_EnableHook(runFn);
            LogVerbosePrintf("Hooked IMediaControl::Run @ %p", runFn);
        } else {
            LogPrintf("ERROR: MH_CreateHook(IMediaControl::Run) failed: %s", MH_StatusToString(st));
        }
        return TRUE;
    }

    HRESULT STDMETHODCALLTYPE Hook_GetCurrentPosition(IMediaSeeking* self, LONGLONG* pCurrent) {
        HRESULT hr = g_origGetCurrentPos(self, pCurrent);
        static volatile LONG s_lastTick = 0;
        DWORD now = GetTickCount();
        DWORD last = static_cast<DWORD>(s_lastTick);
        if ((now - last) >= 2000) {
            if (InterlockedCompareExchange(&s_lastTick, static_cast<LONG>(now), static_cast<LONG>(last)) ==
                static_cast<LONG>(last)) {
                LONGLONG raw = (SUCCEEDED(hr) && pCurrent) ? *pCurrent : 0;
                double secs = static_cast<double>(raw) / 10000000.0;
                LogPrintf("IMediaSeeking::GetCurrentPosition(self=%p) -> %.2fs (raw=%lld, hr=0x%08X)",
                    static_cast<void*>(self), secs, raw, static_cast<unsigned>(hr));
            }
        }
        return hr;
    }

    BOOL CALLBACK InitMediaSeekHookProc(PINIT_ONCE, PVOID param, PVOID*) {
        void* getPosFn = param;
        if (!getPosFn) return FALSE;
        MH_STATUS st = MH_CreateHook(getPosFn,
            reinterpret_cast<void*>(&Hook_GetCurrentPosition),
            reinterpret_cast<void**>(&g_origGetCurrentPos));
        if (st == MH_OK) {
            MH_EnableHook(getPosFn);
            LogVerbosePrintf("Hooked IMediaSeeking::GetCurrentPosition @ %p", getPosFn);
        } else {
            LogPrintf("ERROR: MH_CreateHook(IMediaSeeking::GetCurrentPosition) failed: %s", MH_StatusToString(st));
        }
        return TRUE;
    }

    BOOL CALLBACK InitMediaEventHookProc(PINIT_ONCE, PVOID param, PVOID*) {
        void* getEventFn = param;
        if (!getEventFn) return FALSE;
        MH_STATUS st = MH_CreateHook(getEventFn,
            reinterpret_cast<void*>(&Hook_GetEvent),
            reinterpret_cast<void**>(&g_origGetEvent));
        if (st == MH_OK) {
            MH_EnableHook(getEventFn);
            LogVerbosePrintf("Hooked IMediaEvent::GetEvent @ %p", getEventFn);
        } else {
            LogPrintf("ERROR: MH_CreateHook(IMediaEvent::GetEvent) failed: %s", MH_StatusToString(st));
        }
        return TRUE;
    }

    BOOL CALLBACK InitGraphHooksProc(PINIT_ONCE, PVOID param, PVOID*) {
        auto* ctx = static_cast<GraphHookCtx*>(param);
        if (!ctx || !ctx->renderFn || !ctx->renderFileFn || !ctx->addSourceFilterFn) return FALSE;

        MH_STATUS st0 = MH_CreateHook(ctx->renderFn,
            reinterpret_cast<void*>(&Hook_Render),
            reinterpret_cast<void**>(&g_origRender));
        MH_STATUS st1 = MH_CreateHook(ctx->renderFileFn,
            reinterpret_cast<void*>(&Hook_RenderFile),
            reinterpret_cast<void**>(&g_origRenderFile));
        MH_STATUS st2 = MH_CreateHook(ctx->addSourceFilterFn,
            reinterpret_cast<void*>(&Hook_AddSourceFilter),
            reinterpret_cast<void**>(&g_origAddSourceFilter));

        if (st0 == MH_OK) {
            MH_EnableHook(ctx->renderFn);
            LogVerbosePrintf("Hooked IGraphBuilder::Render @ %p", ctx->renderFn);
        } else {
            LogPrintf("ERROR: MH_CreateHook(Render) failed: %s", MH_StatusToString(st0));
        }

        if (st1 == MH_OK) {
            MH_EnableHook(ctx->renderFileFn);
            LogVerbosePrintf("Hooked IGraphBuilder::RenderFile @ %p", ctx->renderFileFn);
        } else {
            LogPrintf("ERROR: MH_CreateHook(RenderFile) failed: %s", MH_StatusToString(st1));
        }

        if (st2 == MH_OK) {
            MH_EnableHook(ctx->addSourceFilterFn);
            LogVerbosePrintf("Hooked IGraphBuilder::AddSourceFilter @ %p", ctx->addSourceFilterFn);
        } else {
            LogPrintf("ERROR: MH_CreateHook(AddSourceFilter) failed: %s", MH_StatusToString(st2));
        }
        return TRUE;
    }

    const char* MediaTypeLabel(const GUID* pType) {
        if (!pType) return "NULL";
        if (IsEqualGUID(*pType, MEDIATYPE_Video)) return "Video";
        if (IsEqualGUID(*pType, MEDIATYPE_Audio)) return "Audio";
        return "Other";
    }

    void DescribeSource(IUnknown* pSource, wchar_t* outBuf, size_t outCount) {
        if (!outBuf || outCount == 0) return;
        wcscpy_s(outBuf, outCount, L"(null)");
        if (!pSource) return;

        IPin* pPin = nullptr;
        if (SUCCEEDED(pSource->QueryInterface(IID_IPin, reinterpret_cast<void**>(&pPin))) && pPin) {
            PIN_INFO pi = {};
            if (SUCCEEDED(pPin->QueryPinInfo(&pi))) {
                FILTER_INFO fi = {};
                if (pi.pFilter && SUCCEEDED(pi.pFilter->QueryFilterInfo(&fi))) {
                    swprintf_s(outBuf, outCount, L"pin:%s[%s]", fi.achName, pi.achName);
                    if (fi.pGraph) fi.pGraph->Release();
                } else {
                    swprintf_s(outBuf, outCount, L"pin:[%s]", pi.achName);
                }
                if (pi.pFilter) pi.pFilter->Release();
            } else {
                wcscpy_s(outBuf, outCount, L"pin:(unknown)");
            }
            pPin->Release();
            return;
        }

        IBaseFilter* pFilter = nullptr;
        if (SUCCEEDED(pSource->QueryInterface(IID_IBaseFilter, reinterpret_cast<void**>(&pFilter))) && pFilter) {
            FILTER_INFO fi = {};
            if (SUCCEEDED(pFilter->QueryFilterInfo(&fi))) {
                swprintf_s(outBuf, outCount, L"filter:%s", fi.achName);
                if (fi.pGraph) fi.pGraph->Release();
            } else {
                wcscpy_s(outBuf, outCount, L"filter:(unknown)");
            }
            pFilter->Release();
            return;
        }

        swprintf_s(outBuf, outCount, L"unk:%p", static_cast<void*>(pSource));
    }

    void EnsureLavDecodersInGraph(IGraphBuilder* graph, const GUID* pType, IUnknown* pSource) {
        if (!graph) return;
        bool needVideo = false;
        bool needAudio = false;

        if (pType) {
            if (IsEqualGUID(*pType, MEDIATYPE_Video)) {
                needVideo = true;
            } else if (IsEqualGUID(*pType, MEDIATYPE_Audio)) {
                needAudio = true;
            } else {
                needVideo = true;
                needAudio = true;
            }
        } else {
            IPin* pPin = nullptr;
            if (pSource && SUCCEEDED(pSource->QueryInterface(IID_IPin, reinterpret_cast<void**>(&pPin))) && pPin) {
                IEnumMediaTypes* pEnum = nullptr;
                if (SUCCEEDED(pPin->EnumMediaTypes(&pEnum)) && pEnum) {
                    AM_MEDIA_TYPE* pmt = nullptr;
                    if (pEnum->Next(1, &pmt, nullptr) == S_OK && pmt) {
                        if (IsEqualGUID(pmt->majortype, MEDIATYPE_Video)) {
                            needVideo = true;
                        } else if (IsEqualGUID(pmt->majortype, MEDIATYPE_Audio)) {
                            needAudio = true;
                        } else {
                            needVideo = true;
                            needAudio = true;
                        }
                        if (pmt->cbFormat != 0 && pmt->pbFormat) {
                            CoTaskMemFree(pmt->pbFormat);
                        }
                        if (pmt->pUnk) {
                            pmt->pUnk->Release();
                        }
                        CoTaskMemFree(pmt);
                    } else {
                        needVideo = true;
                        needAudio = true;
                    }
                    pEnum->Release();
                } else {
                    needVideo = true;
                    needAudio = true;
                }
                pPin->Release();
            } else {
                needVideo = true;
                needAudio = true;
            }
        }

        if (needVideo) {
            IBaseFilter* existing = nullptr;
            if (SUCCEEDED(graph->FindFilterByName(L"LAV Video Decoder", &existing)) && existing) {
                existing->Release();
            } else {
                TryAddDecoderFilter(graph, g_lavVideo, CLSID_LAVVideoDecoder, L"LAV Video Decoder", true, nullptr);
            }
        }
        if (needAudio) {
            IBaseFilter* existing = nullptr;
            if (SUCCEEDED(graph->FindFilterByName(L"LAV Audio Decoder", &existing)) && existing) {
                existing->Release();
            } else {
                TryAddDecoderFilter(graph, g_lavAudio, CLSID_LAVAudioDecoder, L"LAV Audio Decoder", true, nullptr);
            }
        }
    }

    HRESULT STDMETHODCALLTYPE Hook_RenderStream(
        ICaptureGraphBuilder2* self,
        const GUID* pCategory,
        const GUID* pType,
        IUnknown* pSource,
        IBaseFilter* pfCompressor,
        IBaseFilter* pfRenderer) {

        if (self && PortableLavAvailable()) {
            IGraphBuilder* pGraph = nullptr;
            if (SUCCEEDED(self->GetFiltergraph(&pGraph)) && pGraph) {
                EnsureLavDecodersInGraph(pGraph, pType, pSource);
                pGraph->Release();
            }
        }

        wchar_t srcDesc[256] = {};
        DescribeSource(pSource, srcDesc, 256);

        HRESULT hr = g_origRenderStream(self, pCategory, pType, pSource, pfCompressor, pfRenderer);
        LogVerbosePrintfW(L"ICaptureGraphBuilder2::RenderStream(type=%S, src=%s, renderer=%p) -> hr=0x%08X",
            MediaTypeLabel(pType), srcDesc, static_cast<void*>(pfRenderer), static_cast<unsigned>(hr));
        return hr;
    }

    BOOL CALLBACK InitCaptureGraphHookProc(PINIT_ONCE, PVOID param, PVOID*) {
        void* renderStreamFn = param;
        if (!renderStreamFn) return FALSE;
        MH_STATUS st = MH_CreateHook(renderStreamFn,
            reinterpret_cast<void*>(&Hook_RenderStream),
            reinterpret_cast<void**>(&g_origRenderStream));
        if (st == MH_OK) {
            MH_EnableHook(renderStreamFn);
            LogVerbosePrintf("Hooked ICaptureGraphBuilder2::RenderStream @ %p", renderStreamFn);
        } else {
            LogPrintf("ERROR: MH_CreateHook(RenderStream) failed: %s", MH_StatusToString(st));
        }
        return TRUE;
    }

    HRESULT WINAPI Hook_CoCreateInstance(
        REFCLSID rclsid,
        LPUNKNOWN pUnkOuter,
        DWORD dwClsContext,
        REFIID riid,
        LPVOID* ppv) {

        HRESULT hr = g_origCoCreateInstance(rclsid, pUnkOuter, dwClsContext, riid, ppv);
        if (SUCCEEDED(hr) && ppv && *ppv) {
            if (IsEqualCLSID(rclsid, CLSID_FilterGraph) || IsEqualCLSID(rclsid, CLSID_FilterGraphNoThread)) {
                IUnknown* pUnk = static_cast<IUnknown*>(*ppv);
                IGraphBuilder* pGraph = nullptr;
                if (SUCCEEDED(pUnk->QueryInterface(IID_IGraphBuilder, reinterpret_cast<void**>(&pGraph))) && pGraph) {
                    void** vtable = *reinterpret_cast<void***>(pGraph);
                    // 0: QueryInterface, 1: AddRef, 2: Release
                    // 3: AddFilter, 4: RemoveFilter, 5: EnumFilters, 6: FindFilterByName
                    // 7: ConnectDirect, 8: Reconnect, 9: Disconnect, 10: SetDefaultSyncSource
                    // 11: Connect, 12: Render, 13: RenderFile, 14: AddSourceFilter
                    GraphHookCtx ctx = { vtable[12], vtable[13], vtable[14] };
                    InitOnceExecuteOnce(&g_graphHookOnce, InitGraphHooksProc, &ctx, nullptr);
                    pGraph->Release();
                }
                if (LogIsVerbose()) {
                    IMediaControl* pCtrl = nullptr;
                    if (SUCCEEDED(pUnk->QueryInterface(IID_IMediaControl, reinterpret_cast<void**>(&pCtrl))) && pCtrl) {
                        void** vtable = *reinterpret_cast<void***>(pCtrl);
                        // 0..2: IUnknown, 3..6: IDispatch, 7: Run
                        InitOnceExecuteOnce(&g_mediaCtrlHookOnce, InitMediaCtrlHookProc, vtable[7], nullptr);
                        pCtrl->Release();
                    }
                    IMediaEvent* pEvt = nullptr;
                    if (SUCCEEDED(pUnk->QueryInterface(IID_IMediaEvent, reinterpret_cast<void**>(&pEvt))) && pEvt) {
                        void** vtable = *reinterpret_cast<void***>(pEvt);
                        // 0..2: IUnknown, 3..6: IDispatch, 7: GetEventHandle, 8: GetEvent
                        InitOnceExecuteOnce(&g_mediaEventHookOnce, InitMediaEventHookProc, vtable[8], nullptr);
                        pEvt->Release();
                    }
                    IMediaSeeking* pSeek = nullptr;
                    if (SUCCEEDED(pUnk->QueryInterface(IID_IMediaSeeking, reinterpret_cast<void**>(&pSeek))) && pSeek) {
                        void** vtable = *reinterpret_cast<void***>(pSeek);
                        // vtable[12] == IMediaSeeking::GetCurrentPosition (offset 0x30, verified at 0x0055577B)
                        InitOnceExecuteOnce(&g_mediaSeekHookOnce, InitMediaSeekHookProc, vtable[12], nullptr);
                        pSeek->Release();
                    }
                }
            } else if (IsEqualCLSID(rclsid, CLSID_CaptureGraphBuilder2)) {
                IUnknown* pUnk = static_cast<IUnknown*>(*ppv);
                ICaptureGraphBuilder2* pCap = nullptr;
                if (SUCCEEDED(pUnk->QueryInterface(IID_ICaptureGraphBuilder2, reinterpret_cast<void**>(&pCap))) && pCap) {
                    void** vtable = *reinterpret_cast<void***>(pCap);
                    // 0..2: IUnknown, 3: SetFiltergraph, 4: GetFiltergraph,
                    // 5: SetOutputFileName, 6: FindInterface, 7: RenderStream
                    InitOnceExecuteOnce(&g_captureGraphHookOnce, InitCaptureGraphHookProc, vtable[7], nullptr);
                    pCap->Release();
                }
            }
        }
        return hr;
    }
} // namespace

bool InstallDirectShowLavHook() {
    MH_STATUS st = MH_CreateHookApi(
        L"ole32.dll",
        "CoCreateInstance",
        reinterpret_cast<void*>(&Hook_CoCreateInstance),
        reinterpret_cast<void**>(&g_origCoCreateInstance));
    if (st != MH_OK) {
        LogPrintf("ERROR: MH_CreateHookApi(ole32.dll!CoCreateInstance) failed: %s", MH_StatusToString(st));
        return false;
    }
    LogPrintf("Hooked ole32.dll!CoCreateInstance (portable LAV present: %s)",
        PortableLavAvailable() ? "yes" : "no - will use system DirectShow/LAV");
    return true;
}
