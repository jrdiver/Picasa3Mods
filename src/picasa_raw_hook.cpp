#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>
#include <utility>

#define LIBRAW_NODLL
#include "libraw/libraw.h"

#include "MinHook.h"
#include "picasa_raw_hook.h"
#include "lens_correction.h"
#include "raw_tone_match.h"
#include "log.h"
#include "raw_helper_protocol.h"

namespace {
    // Verified RVAs for Picasa 3.9.141.259 (ImageBase = 0x00400000, ASLR = False)
    constexpr uintptr_t kRva_DecodeRaw          = 0x004CFEB0; // VA 0x008CFEB0
    constexpr uintptr_t kRva_YtImageResize      = 0x005A9C90; // VA 0x009A9C90
    constexpr uintptr_t kRva_YtByteBufferResize = 0x005BD220; // VA 0x009BD220

    // Verified RVAs for PicasaPhotoViewer.exe 3.9.141.259 (ImageBase = 0x00400000, ASLR = False)
    constexpr uintptr_t kPvRva_DecodeRaw               = 0x00069BB0; // VA 0x00469BB0
    constexpr uintptr_t kPvRva_YtImageResize           = 0x000DC990; // VA 0x004DC990
    constexpr uintptr_t kPvRva_YtByteBufferResize      = 0x00122540; // VA 0x00522540
    constexpr uintptr_t kPvRva_GetFileTypeFromFilename = 0x0012CA00; // VA 0x0052CA00

    constexpr uint8_t kSig_DecodeRaw[8]               = { 0x83, 0xEC, 0x10, 0x53, 0x56, 0x57, 0x8B, 0xF8 };
    constexpr uint8_t kSig_YtImageResize[8]           = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x83, 0xEC };
    constexpr uint8_t kSig_YtByteBufferResize[8]      = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x53, 0x56 };
    constexpr uint8_t kSig_PvGetFileTypeFromFilename[8] = { 0x85, 0xD2, 0x74, 0x69, 0x80, 0x3A, 0x00, 0x74 };

    void* g_origPvGetFileType = nullptr;

    constexpr int kRawResultOk        = 0;
    constexpr int kRawResultError     = -1;
    constexpr int kRawResultCancelled = 0xF4242;

    #pragma pack(push, 4)
    struct YtImage {
        uint32_t field00;    // +0x00
        uint32_t stride;     // +0x04 (pixels per row)
        uint32_t width;      // +0x08
        uint32_t height;     // +0x0C
        uint8_t* pixels;     // +0x10 (4 bytes/pixel, BGRX top-down)
        uint16_t field14;    // +0x14
        uint16_t field16;    // +0x16
        uint32_t field18;    // +0x18
        uint32_t field1C;    // +0x1C
        int32_t  field20;    // +0x20
        uint32_t field24;    // +0x24
    }; // 0x28

    struct PicasaRawStream {
        uint32_t field00;    // +0x00
        void*    fp;         // +0x04 (MSVC 8.0 FILE* - NEVER pass to our CRT!)
        uint32_t field08;    // +0x08
        uint32_t field0C;    // +0x0C
        uint32_t field10;    // +0x10
        uint8_t* memBuf;     // +0x14 (non-null if reading from memory buffer)
        uint32_t memPos;     // +0x18
        uint32_t memSize;    // +0x1C
        void*    ytFilename; // +0x20 (ytString: c_str at +4)
    };

    struct PicasaRawInput {
        uint32_t         outThumbSize;  // +0x00
        uint8_t*         outThumbBuf;   // +0x04
        YtImage          outImg;        // +0x08..0x2F
        PicasaRawStream* stream;        // +0x30
        volatile int32_t cancelFlag;    // +0x34
        uint8_t          identifyOnly;  // +0x38
        uint8_t          metadataOnly;  // +0x39
        uint8_t          extractThumb;  // +0x3A
        uint8_t          pad3B;         // +0x3B
        uint32_t         outFlip;       // +0x3C (dcraw flip: 0, 3, 5, 6)
        uint32_t         metadataMask;  // +0x40
    }; // 0x44
    #pragma pack(pop)

    static_assert(sizeof(YtImage) == 0x28, "YtImage size mismatch");
    static_assert(sizeof(PicasaRawInput) == 0x44, "PicasaRawInput size mismatch");

    // LibRaw C API function pointer types
    using FnLibRawInit               = libraw_data_t* (__cdecl*)(unsigned int flags);
    using FnLibRawOpenWFile          = int (__cdecl*)(libraw_data_t*, const wchar_t*);
    using FnLibRawOpenBuffer         = int (__cdecl*)(libraw_data_t*, const void*, size_t);
    using FnLibRawAdjustSizesInfo    = int (__cdecl*)(libraw_data_t*);
    using FnLibRawUnpack             = int (__cdecl*)(libraw_data_t*);
    using FnLibRawDcrawProcess       = int (__cdecl*)(libraw_data_t*);
    using FnLibRawMakeMemImage       = libraw_processed_image_t* (__cdecl*)(libraw_data_t*, int* errc);
    using FnLibRawUnpackThumb        = int (__cdecl*)(libraw_data_t*);
    using FnLibRawMakeMemThumb       = libraw_processed_image_t* (__cdecl*)(libraw_data_t*, int* errc);
    using FnLibRawClearMem           = void (__cdecl*)(libraw_processed_image_t*);
    using FnLibRawFreeImage          = void (__cdecl*)(libraw_data_t*);
    using FnLibRawRecycleDatastream  = void (__cdecl*)(libraw_data_t*);
    using FnLibRawClose              = void (__cdecl*)(libraw_data_t*);
    using FnLibRawStrError           = const char* (__cdecl*)(int errorcode);

    struct LibRawApi {
        HMODULE hMod = nullptr;
        FnLibRawInit              init = nullptr;
        FnLibRawOpenWFile         open_wfile = nullptr;
        FnLibRawOpenBuffer        open_buffer = nullptr;
        FnLibRawAdjustSizesInfo   adjust_sizes_info_only = nullptr;
        FnLibRawUnpack            unpack = nullptr;
        FnLibRawDcrawProcess      dcraw_process = nullptr;
        FnLibRawMakeMemImage      make_mem_image = nullptr;
        FnLibRawUnpackThumb       unpack_thumb = nullptr;
        FnLibRawMakeMemThumb      make_mem_thumb = nullptr;
        FnLibRawClearMem          clear_mem = nullptr;
        FnLibRawFreeImage         free_image = nullptr;          // optional
        FnLibRawRecycleDatastream recycle_datastream = nullptr;  // optional
        FnLibRawClose             close = nullptr;
        FnLibRawStrError          strerror = nullptr;
    };

    LibRawApi g_lr;
    bool g_hasLocalLibRaw = false;
    bool g_helperAvailable = false;
    bool g_libRawActive = false;
    std::wstring g_helperExePath;
    std::wstring g_helperDir;
    void* g_origDecodeRaw = nullptr;
    uintptr_t g_addrYtImageResize = 0;
    uintptr_t g_addrYtByteBufferResize = 0;

    // 64-bit out-of-process helper state
    INIT_ONCE g_helperCsOnce = INIT_ONCE_STATIC_INIT;
    CRITICAL_SECTION g_helperCs;
    bool g_helperCsInitialized = false;
    HANDLE g_helperJob = nullptr;
    HANDLE g_helperProc = nullptr;
    std::wstring g_helperPipeName;
    uint32_t g_helperGen = 0;
    std::atomic<uint64_t> g_inShmSeq{ 1 };

    BOOL CALLBACK InitHelperCs(PINIT_ONCE, PVOID, PVOID*) {
        InitializeCriticalSection(&g_helperCs);
        g_helperCsInitialized = true;
        return TRUE;
    }

    INIT_ONCE g_rawDecodeCsOnce = INIT_ONCE_STATIC_INIT;
    CRITICAL_SECTION g_rawDecodeCs;

    BOOL CALLBACK InitRawDecodeCs(PINIT_ONCE, PVOID, PVOID*) {
        InitializeCriticalSection(&g_rawDecodeCs);
        return TRUE;
    }

    struct ScopedRawDecodeLock {
        ScopedRawDecodeLock() {
            InitOnceExecuteOnce(&g_rawDecodeCsOnce, InitRawDecodeCs, nullptr, nullptr);
            EnterCriticalSection(&g_rawDecodeCs);
        }
        ~ScopedRawDecodeLock() {
            LeaveCriticalSection(&g_rawDecodeCs);
        }
        ScopedRawDecodeLock(const ScopedRawDecodeLock&) = delete;
        ScopedRawDecodeLock& operator=(const ScopedRawDecodeLock&) = delete;
    };

    struct RawConfig {
        bool useCameraWB = true;
        bool autoBright = false;
        int highlightMode = 0;
        int fbddNoiseReduction = 1;
        float waveletDenoise = 0.0f;
        int demosaicQuality = 2;
        bool halfSize = false;
        bool previewHalfSize = true;
        bool lensCorrection = true;
        bool lensVignetting = true;
        bool lensAutoScale = true;
        bool matchCameraLook = true;
        float exposureEV = 0.0f;
        bool use64BitHelper = true;
        int helperIdleExitSeconds = 60;
        int helperMaxConcurrent = 3;
    };

    bool FileExistsW(const std::wstring& path) {
        if (path.empty()) return false;
        DWORD attr = GetFileAttributesW(path.c_str());
        return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
    }

    std::wstring GetExeDir() {
        wchar_t buf[MAX_PATH] = {};
        DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
        if (len == 0 || len >= MAX_PATH) return L"";
        std::wstring p(buf, len);
        size_t pos = p.find_last_of(L"\\/");
        return (pos == std::wstring::npos) ? L"" : p.substr(0, pos);
    }

    std::wstring FindIniPath() {
        wchar_t localAppData[MAX_PATH] = {};
        DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
        if (len > 0 && len < MAX_PATH - 48) {
            std::wstring primary = std::wstring(localAppData, len) + L"\\PicasaMod\\PicasaMod.ini";
            if (FileExistsW(primary)) return primary;
        }
        std::wstring exeDir = GetExeDir();
        if (!exeDir.empty()) {
            std::wstring fallback = exeDir + L"\\PicasaMod.ini";
            if (FileExistsW(fallback)) return fallback;
        }
        return L"";
    }

    RawConfig LoadRawConfig() {
        RawConfig cfg;
        std::wstring ini = FindIniPath();
        if (ini.empty()) return cfg;
        cfg.useCameraWB = GetPrivateProfileIntW(L"Raw", L"UseCameraWB", 1, ini.c_str()) != 0;
        cfg.autoBright = GetPrivateProfileIntW(L"Raw", L"AutoBright", 0, ini.c_str()) != 0;
        cfg.highlightMode = static_cast<int>(GetPrivateProfileIntW(L"Raw", L"HighlightMode", 0, ini.c_str()));
        if (cfg.highlightMode < 0) cfg.highlightMode = 0;
        if (cfg.highlightMode > 9) cfg.highlightMode = 9;
        cfg.fbddNoiseReduction = static_cast<int>(GetPrivateProfileIntW(L"Raw", L"FbddNoiseReduction", 1, ini.c_str()));
        if (cfg.fbddNoiseReduction < 0) cfg.fbddNoiseReduction = 0;
        if (cfg.fbddNoiseReduction > 2) cfg.fbddNoiseReduction = 2;
        wchar_t wdBuf[64] = {};
        GetPrivateProfileStringW(L"Raw", L"WaveletDenoise", L"0", wdBuf, 64, ini.c_str());
        cfg.waveletDenoise = static_cast<float>(wcstod(wdBuf, nullptr));
        if (cfg.waveletDenoise < 0.0f) cfg.waveletDenoise = 0.0f;
        cfg.demosaicQuality = static_cast<int>(GetPrivateProfileIntW(L"Raw", L"DemosaicQuality", 2, ini.c_str()));
        if (cfg.demosaicQuality < 0) cfg.demosaicQuality = 0;
        if (cfg.demosaicQuality > 12) cfg.demosaicQuality = 12;
        cfg.halfSize = GetPrivateProfileIntW(L"Raw", L"HalfSize", 0, ini.c_str()) != 0;
        cfg.previewHalfSize = GetPrivateProfileIntW(L"Raw", L"PreviewHalfSize", 1, ini.c_str()) != 0;
        cfg.lensCorrection = GetPrivateProfileIntW(L"Raw", L"LensCorrection", 1, ini.c_str()) != 0;
        cfg.lensVignetting = GetPrivateProfileIntW(L"Raw", L"LensVignetting", 1, ini.c_str()) != 0;
        cfg.lensAutoScale = GetPrivateProfileIntW(L"Raw", L"LensAutoScale", 1, ini.c_str()) != 0;
        cfg.matchCameraLook = GetPrivateProfileIntW(L"Raw", L"MatchCameraLook", 1, ini.c_str()) != 0;
        wchar_t evBuf[64] = {};
        GetPrivateProfileStringW(L"Raw", L"ExposureEV", L"0.0", evBuf, 64, ini.c_str());
        cfg.exposureEV = static_cast<float>(wcstod(evBuf, nullptr));
        if (cfg.exposureEV < -3.0f) cfg.exposureEV = -3.0f;
        if (cfg.exposureEV > 3.0f) cfg.exposureEV = 3.0f;
        cfg.use64BitHelper = GetPrivateProfileIntW(L"Raw", L"Use64BitHelper", 1, ini.c_str()) != 0;
        cfg.helperIdleExitSeconds = static_cast<int>(GetPrivateProfileIntW(L"Raw", L"HelperIdleExitSeconds", 60, ini.c_str()));
        if (cfg.helperIdleExitSeconds < 0) cfg.helperIdleExitSeconds = 0;
        cfg.helperMaxConcurrent = static_cast<int>(GetPrivateProfileIntW(L"Raw", L"HelperMaxConcurrent", 3, ini.c_str()));
        if (cfg.helperMaxConcurrent < 1) cfg.helperMaxConcurrent = 1;
        if (cfg.helperMaxConcurrent > 8) cfg.helperMaxConcurrent = 8;
        return cfg;
    }

    std::wstring Utf8OrAnsiToWide(const char* s) {
        if (!s || !s[0]) return L"";
        int len = static_cast<int>(std::strlen(s));
        int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, len, nullptr, 0);
        UINT cp = CP_UTF8;
        DWORD flags = MB_ERR_INVALID_CHARS;
        if (needed <= 0) {
            cp = CP_ACP;
            flags = 0;
            needed = MultiByteToWideChar(cp, flags, s, len, nullptr, 0);
        }
        if (needed <= 0) return L"";
        std::wstring out(needed, L'\0');
        MultiByteToWideChar(cp, flags, s, len, &out[0], needed);
        return out;
    }

    bool VerifySig(const char* name, uintptr_t addr, const uint8_t* sig, size_t len) {
        const auto* p = reinterpret_cast<const uint8_t*>(addr);
        if (std::memcmp(p, sig, len) == 0) return true;
        LogPrintf("ERROR: LibRaw hook signature mismatch for %s @ 0x%08X (got %02X %02X %02X %02X)",
            name, static_cast<unsigned>(addr), p[0], p[1], p[2], p[3]);
        return false;
    }

    template <typename T>
    bool ResolveProc(HMODULE hMod, const char* name, T& outFn) {
        outFn = reinterpret_cast<T>(GetProcAddress(hMod, name));
        if (!outFn) {
            LogPrintf("ERROR: LibRaw export missing: %s", name);
            return false;
        }
        return true;
    }

    bool LoadLibRawDll() {
        std::wstring ini = FindIniPath();
        if (!ini.empty() && GetPrivateProfileIntW(L"Raw", L"EnableLibRaw", 1, ini.c_str()) == 0) {
            LogPrintf("LibRaw: disabled by [Raw] EnableLibRaw=0 -> using legacy dcraw");
            return false;
        }

        std::wstring exeDir = GetExeDir();
        if (exeDir.empty()) return false;

        std::wstring dllPath = exeDir + L"\\mods\\raw\\libraw.dll";
        if (!FileExistsW(dllPath)) {
            LogVerbosePrintf("LibRaw: libraw.dll not found under mods\\raw\\ -> using legacy dcraw");
            return false;
        }

        HMODULE hMod = LoadLibraryExW(dllPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!hMod) {
            LogPrintfW(L"ERROR: Failed to load %s (err=%lu)", dllPath.c_str(), GetLastError());
            return false;
        }

        LibRawApi api;
        api.hMod = hMod;
        bool ok = true;
        ok &= ResolveProc(hMod, "libraw_init", api.init);
        ok &= ResolveProc(hMod, "libraw_open_wfile", api.open_wfile);
        ok &= ResolveProc(hMod, "libraw_open_buffer", api.open_buffer);
        ok &= ResolveProc(hMod, "libraw_adjust_sizes_info_only", api.adjust_sizes_info_only);
        ok &= ResolveProc(hMod, "libraw_unpack", api.unpack);
        ok &= ResolveProc(hMod, "libraw_dcraw_process", api.dcraw_process);
        ok &= ResolveProc(hMod, "libraw_dcraw_make_mem_image", api.make_mem_image);
        ok &= ResolveProc(hMod, "libraw_unpack_thumb", api.unpack_thumb);
        ok &= ResolveProc(hMod, "libraw_dcraw_make_mem_thumb", api.make_mem_thumb);
        ok &= ResolveProc(hMod, "libraw_dcraw_clear_mem", api.clear_mem);
        ok &= ResolveProc(hMod, "libraw_close", api.close);
        ok &= ResolveProc(hMod, "libraw_strerror", api.strerror);
        // Optional memory-trim helpers (present in LibRaw 0.22.3)
        api.free_image = reinterpret_cast<FnLibRawFreeImage>(GetProcAddress(hMod, "libraw_free_image"));
        api.recycle_datastream = reinterpret_cast<FnLibRawRecycleDatastream>(GetProcAddress(hMod, "libraw_recycle_datastream"));

        if (!ok) {
            FreeLibrary(hMod);
            return false;
        }

        g_lr = api;
        LogPrintfW(L"Loaded LibRaw module: %s", dllPath.c_str());
        return true;
    }

    __declspec(noinline) int CallOrigDecodeRaw(
        PicasaRawInput* params, int arg1, int* outW, int* outH, void* outMetadata) {
        int res = kRawResultError;
        void* fn = g_origDecodeRaw;
        __asm {
            push ecx
            push edx
            push outMetadata
            push outH
            push outW
            push arg1
            mov eax, params
            call fn
            add esp, 0x10
            pop edx
            pop ecx
            mov res, eax
        }
        return res;
    }

    // ytImage_Resize (0x009A9C90): ECX=width, EDX=height, [ESP+4]=YtImage*, ret 4
    __declspec(noinline) int CallYtImageResize(YtImage* img, uint32_t width, uint32_t height) {
        int res = kRawResultError;
        uintptr_t fn = g_addrYtImageResize;
        __asm {
            push ecx
            push edx
            push img
            mov ecx, width
            mov edx, height
            call fn
            pop edx
            pop ecx
            mov res, eax
        }
        return res;
    }

    // ytByteBuffer_Resize (0x009BD220): EAX=PicasaRawInput*, EDI=byteSize, [ESP+4]=zeroFill, ret 4
    __declspec(noinline) int CallYtByteBufferResize(PicasaRawInput* params, uint32_t byteSize) {
        int res = kRawResultError;
        uintptr_t fn = g_addrYtByteBufferResize;
        __asm {
            push ecx
            push edx
            push edi
            push 0
            mov edi, byteSize
            mov eax, params
            call fn
            pop edi
            pop edx
            pop ecx
            mov res, eax
        }
        return res;
    }

    const char* SafeStrError(int code) {
        return g_lr.strerror ? g_lr.strerror(code) : "unknown";
    }

    const char* GetStreamFilenameCStr(const PicasaRawStream* stream) {
        if (!stream || !stream->ytFilename) return "";
        return reinterpret_cast<const char*>(stream->ytFilename) + 4;
    }

    // --- 64-bit out-of-process helper client ---

    bool DetectHelper64() {
        std::wstring ini = FindIniPath();
        if (!ini.empty() && GetPrivateProfileIntW(L"Raw", L"EnableLibRaw", 1, ini.c_str()) == 0) {
            return false;
        }
        if (!ini.empty() && GetPrivateProfileIntW(L"Raw", L"Use64BitHelper", 1, ini.c_str()) == 0) {
            LogVerbosePrintf("LibRaw64 helper: disabled by [Raw] Use64BitHelper=0");
            return false;
        }

        std::wstring exeDir = GetExeDir();
        if (exeDir.empty()) return false;

        std::wstring helperDir = exeDir + L"\\mods\\raw\\x64";
        std::wstring helperExe = helperDir + L"\\picasa_raw_helper64.exe";
        std::wstring helperDll = helperDir + L"\\libraw.dll";

        if (FileExistsW(helperExe) && FileExistsW(helperDll)) {
            g_helperDir = helperDir;
            g_helperExePath = helperExe;
            LogPrintfW(L"LibRaw64 helper detected: %s", helperExe.c_str());
            return true;
        }
        LogVerbosePrintf("LibRaw64 helper not found under mods\\raw\\x64\\");
        return false;
    }

    void CloseHelperHandlesLocked() {
        if (g_helperProc != nullptr) {
            CloseHandle(g_helperProc);
            g_helperProc = nullptr;
        }
        if (g_helperJob != nullptr) {
            CloseHandle(g_helperJob);
            g_helperJob = nullptr;
        }
        g_helperPipeName.clear();
    }

    HANDLE ConnectToHelperPipe(const std::wstring& pipeName, DWORD timeoutMs) {
        const ULONGLONG start = GetTickCount64();
        while (true) {
            HANDLE hPipe = CreateFileW(
                pipeName.c_str(),
                GENERIC_READ | GENERIC_WRITE,
                0,
                nullptr,
                OPEN_EXISTING,
                0,
                nullptr);
            if (hPipe != INVALID_HANDLE_VALUE) {
                return hPipe;
            }
            DWORD err = GetLastError();
            if (err == ERROR_PIPE_BUSY) {
                if ((GetTickCount64() - start) >= timeoutMs) {
                    return INVALID_HANDLE_VALUE;
                }
                WaitNamedPipeW(pipeName.c_str(), 100);
                continue;
            }
            if (err == ERROR_FILE_NOT_FOUND) {
                if (timeoutMs == 0 || (GetTickCount64() - start) >= timeoutMs) {
                    return INVALID_HANDLE_VALUE;
                }
                Sleep(20);
                continue;
            }
            return INVALID_HANDLE_VALUE;
        }
    }

    bool PingHelperPipe(const std::wstring& pipeName, DWORD timeoutMs) {
        HANDLE hPipe = ConnectToHelperPipe(pipeName, timeoutMs);
        if (hPipe == INVALID_HANDLE_VALUE) return false;

        RawHelperProto::RawHelperRequest req = {};
        req.magic = RawHelperProto::kMagic;
        req.version = RawHelperProto::kVersion;
        req.op = RawHelperProto::RAW_OP_PING;

        RawHelperProto::RawHelperResponse resp = {};
        bool ok = RawHelperProto::PipeWriteExact(hPipe, &req, sizeof(req)) &&
                  RawHelperProto::PipeReadExact(hPipe, &resp, sizeof(resp)) &&
                  resp.magic == RawHelperProto::kMagic &&
                  resp.version == RawHelperProto::kVersion &&
                  resp.status == RawHelperProto::RAW_STATUS_OK;
        CloseHandle(hPipe);
        return ok;
    }

    bool EnsureHelperRunning(const RawConfig& cfg, std::wstring& outPipeName) {
        InitOnceExecuteOnce(&g_helperCsOnce, InitHelperCs, nullptr, nullptr);
        EnterCriticalSection(&g_helperCs);

        if (g_helperProc != nullptr && !g_helperPipeName.empty()) {
            if (WaitForSingleObject(g_helperProc, 0) == WAIT_TIMEOUT) {
                outPipeName = g_helperPipeName;
                LeaveCriticalSection(&g_helperCs);
                return true;
            }
            CloseHelperHandlesLocked();
        }

        const DWORD selfPid = GetCurrentProcessId();
        const uint32_t gen = ++g_helperGen;
        wchar_t pipeBuf[128] = {};
        swprintf_s(pipeBuf, L"\\\\.\\pipe\\PicasaMod_Raw64_%lu_%u",
            static_cast<unsigned long>(selfPid), gen);
        std::wstring pipeName(pipeBuf);

        HANDLE hJob = CreateJobObjectW(nullptr, nullptr);
        if (hJob) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli = {};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (!SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli))) {
                LogVerbosePrintf("LibRaw64: SetInformationJobObject failed (err=%lu)", GetLastError());
                CloseHandle(hJob);
                hJob = nullptr;
            }
        }

        wchar_t cmdBuf[1024] = {};
        swprintf_s(cmdBuf,
            L"\"%s\" --parent-pid %lu --pipe \"%s\" --idle-exit %d --max-concurrent %d",
            g_helperExePath.c_str(),
            static_cast<unsigned long>(selfPid),
            pipeName.c_str(),
            cfg.helperIdleExitSeconds,
            cfg.helperMaxConcurrent);

        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi = {};
        BOOL created = CreateProcessW(
            g_helperExePath.c_str(),
            cmdBuf,
            nullptr,
            nullptr,
            FALSE,
            CREATE_SUSPENDED | CREATE_NO_WINDOW,
            nullptr,
            g_helperDir.c_str(),
            &si,
            &pi);
        if (!created) {
            LogPrintf("ERROR: Failed to launch LibRaw64 helper (err=%lu)", GetLastError());
            if (hJob) CloseHandle(hJob);
            LeaveCriticalSection(&g_helperCs);
            return false;
        }

        if (hJob) {
            if (!AssignProcessToJobObject(hJob, pi.hProcess)) {
                // Parent-PID watchdog inside the helper still guarantees exit if job assignment fails.
                LogVerbosePrintf("LibRaw64: AssignProcessToJobObject failed (err=%lu); relying on parent watchdog",
                    GetLastError());
                CloseHandle(hJob);
                hJob = nullptr;
            }
        }

        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);

        // Wait up to 3 seconds for the named pipe to come online, aborting early if process exits.
        bool ready = false;
        const ULONGLONG start = GetTickCount64();
        while ((GetTickCount64() - start) < 3000ULL) {
            if (WaitForSingleObject(pi.hProcess, 0) != WAIT_TIMEOUT) {
                DWORD exitCode = 0;
                GetExitCodeProcess(pi.hProcess, &exitCode);
                LogPrintf("ERROR: LibRaw64 helper exited during startup (code=%lu)", exitCode);
                break;
            }
            if (PingHelperPipe(pipeName, 50)) {
                ready = true;
                break;
            }
            Sleep(20);
        }

        if (!ready) {
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hProcess);
            if (hJob) CloseHandle(hJob);
            LeaveCriticalSection(&g_helperCs);
            return false;
        }

        g_helperJob = hJob;
        g_helperProc = pi.hProcess;
        g_helperPipeName = pipeName;
        outPipeName = pipeName;
        LogVerbosePrintf("LibRaw64 helper started (PID=%lu, pipe=%ls)",
            static_cast<unsigned long>(pi.dwProcessId), pipeName.c_str());

        LeaveCriticalSection(&g_helperCs);
        return true;
    }

    bool SendHelperRequest(
        const RawConfig& cfg,
        const RawHelperProto::RawHelperRequest& req,
        const std::wstring& widePath,
        RawHelperProto::RawHelperResponse& outResp,
        HANDLE& outConnectedPipe) {
        outConnectedPipe = INVALID_HANDLE_VALUE;
        for (int attempt = 0; attempt < 2; ++attempt) {
            std::wstring pipeName;
            if (!EnsureHelperRunning(cfg, pipeName)) {
                return false;
            }

            HANDLE hPipe = ConnectToHelperPipe(pipeName, 100);
            if (hPipe == INVALID_HANDLE_VALUE) {
                // Helper likely idle-exited right before connecting; clear handle and respawn once.
                InitOnceExecuteOnce(&g_helperCsOnce, InitHelperCs, nullptr, nullptr);
                EnterCriticalSection(&g_helperCs);
                if (g_helperPipeName == pipeName) {
                    CloseHelperHandlesLocked();
                }
                LeaveCriticalSection(&g_helperCs);
                continue;
            }

            bool sent = RawHelperProto::PipeWriteExact(hPipe, &req, sizeof(req));
            if (sent && req.pathChars > 0) {
                sent = RawHelperProto::PipeWriteExact(
                    hPipe, widePath.data(), req.pathChars * sizeof(wchar_t));
            }
            if (!sent || !RawHelperProto::PipeReadExact(hPipe, &outResp, sizeof(outResp)) ||
                outResp.magic != RawHelperProto::kMagic || outResp.version != RawHelperProto::kVersion) {
                CloseHandle(hPipe);
                if (attempt == 0) {
                    InitOnceExecuteOnce(&g_helperCsOnce, InitHelperCs, nullptr, nullptr);
                    EnterCriticalSection(&g_helperCs);
                    if (g_helperPipeName == pipeName) {
                        CloseHelperHandlesLocked();
                    }
                    LeaveCriticalSection(&g_helperCs);
                    continue;
                }
                return false;
            }

            outConnectedPipe = hPipe;
            return true;
        }
        return false;
    }

    void FinishHelperPipe(HANDLE hPipe, bool sendAck) {
        if (hPipe == INVALID_HANDLE_VALUE) return;
        if (sendAck) {
            const uint32_t ack = RawHelperProto::kAckMagic;
            RawHelperProto::PipeWriteExact(hPipe, &ack, sizeof(ack));
        }
        CloseHandle(hPipe);
    }

    uint32_t BuildHelperFlags(const RawConfig& cfg, bool forceHalfSize) {
        uint32_t flags = 0;
        if (cfg.useCameraWB)     flags |= RawHelperProto::RAW_FLAG_USE_CAMERA_WB;
        if (cfg.autoBright)      flags |= RawHelperProto::RAW_FLAG_AUTO_BRIGHT;
        if (cfg.halfSize)        flags |= RawHelperProto::RAW_FLAG_HALF_SIZE;
        if (cfg.previewHalfSize) flags |= RawHelperProto::RAW_FLAG_PREVIEW_HALF;
        if (forceHalfSize)       flags |= RawHelperProto::RAW_FLAG_FORCE_HALF_SIZE;
        if (cfg.lensCorrection)  flags |= RawHelperProto::RAW_FLAG_LENS_CORRECTION;
        if (cfg.lensVignetting)  flags |= RawHelperProto::RAW_FLAG_LENS_VIGNETTING;
        if (cfg.lensAutoScale)   flags |= RawHelperProto::RAW_FLAG_LENS_AUTO_SCALE;
        if (cfg.matchCameraLook) flags |= RawHelperProto::RAW_FLAG_MATCH_CAMERA_LOOK;
        return flags;
    }

    void RunNativeMetadataPass(PicasaRawInput* params, int arg1, void* outMetadata) {
        if (!outMetadata) return;
        const uint8_t savedMeta = params->metadataOnly;
        const uint8_t savedThumb = params->extractThumb;
        const uint32_t savedMemPos = params->stream->memPos;
        params->metadataOnly = 1;
        params->extractThumb = 0;
        CallOrigDecodeRaw(params, arg1, nullptr, nullptr, outMetadata);
        params->metadataOnly = savedMeta;
        params->extractThumb = savedThumb;
        params->stream->memPos = savedMemPos;
    }

    // Returns true if the 64-bit helper completely handled the request (wrote *outResult).
    // Returns false if the caller should fall back to in-process 32-bit LibRaw or dcraw.
    bool TryHandleWithHelper64(
        PicasaRawInput* params,
        int arg1,
        int* outW,
        int* outH,
        void* outMetadata,
        const RawConfig& cfg,
        const char* fileCStr,
        int& outResult) {

        std::wstring widePath;
        if (fileCStr[0] != '\0') {
            widePath = Utf8OrAnsiToWide(fileCStr);
            if (widePath.size() > RawHelperProto::kMaxPathChars) {
                widePath.clear();
            }
        }

        const bool haveFileOnDisk = (!widePath.empty() && FileExistsW(widePath));
        HANDLE hInShm = nullptr;
        wchar_t inShmName[64] = {};
        uint64_t inMemBytes = 0;

        // Prefer passing the file path directly so the 64-bit helper reads from disk without
        // allocating/copying up to 60+ MB of temporary RAW bytes inside 32-bit Picasa.
        if (!haveFileOnDisk) {
            widePath.clear();
            if (params->stream->memBuf != nullptr && params->stream->memSize > 0) {
                inMemBytes = params->stream->memSize;
                uint64_t seq = g_inShmSeq.fetch_add(1, std::memory_order_relaxed);
                swprintf_s(inShmName, L"Local\\PicasaRawIn_%lu_%llu",
                    static_cast<unsigned long>(GetCurrentProcessId()),
                    static_cast<unsigned long long>(seq));
                hInShm = CreateFileMappingW(
                    INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                    0, params->stream->memSize, inShmName);
                if (!hInShm) {
                    return false;
                }
                void* dst = MapViewOfFile(hInShm, FILE_MAP_WRITE, 0, 0, params->stream->memSize);
                if (!dst) {
                    CloseHandle(hInShm);
                    return false;
                }
                std::memcpy(dst, params->stream->memBuf, params->stream->memSize);
                UnmapViewOfFile(dst);
            } else {
                return false;
            }
        }

        auto closeInShm = [&]() {
            if (hInShm) {
                CloseHandle(hInShm);
                hInShm = nullptr;
            }
        };

        auto initBaseReq = [&](uint32_t op, bool forceHalfSize) -> RawHelperProto::RawHelperRequest {
            RawHelperProto::RawHelperRequest r = {};
            r.magic = RawHelperProto::kMagic;
            r.version = RawHelperProto::kVersion;
            r.op = op;
            r.flags = BuildHelperFlags(cfg, forceHalfSize);
            r.highlightMode = cfg.highlightMode;
            r.fbddNoiseReduction = cfg.fbddNoiseReduction;
            r.demosaicQuality = cfg.demosaicQuality;
            r.arg1 = arg1;
            r.waveletDenoise = cfg.waveletDenoise;
            r.exposureEV = cfg.exposureEV;
            r.pathChars = static_cast<uint32_t>(widePath.size());
            r.inMemBytes = inMemBytes;
            if (inMemBytes > 0) {
                wcsncpy_s(r.inShmName, inShmName, _TRUNCATE);
            }
            return r;
        };

        // 1. Identify / metadata-only
        if (params->identifyOnly != 0 || params->metadataOnly != 0) {
            RawHelperProto::RawHelperResponse resp = {};
            HANDLE hPipe = INVALID_HANDLE_VALUE;
            bool ok = SendHelperRequest(cfg, initBaseReq(RawHelperProto::RAW_OP_IDENTIFY, false), widePath, resp, hPipe);
            closeInShm();
            if (!ok) return false;
            FinishHelperPipe(hPipe, false);
            if (resp.status == RawHelperProto::RAW_STATUS_UNSUPPORTED) {
                outResult = CallOrigDecodeRaw(params, arg1, outW, outH, outMetadata);
                return true;
            }
            if (resp.status != RawHelperProto::RAW_STATUS_OK) {
                outResult = kRawResultError;
                return true;
            }
            if (outMetadata) RunNativeMetadataPass(params, arg1, outMetadata);
            if (outW) *outW = resp.origW;
            if (outH) *outH = resp.origH;
            outResult = kRawResultOk;
            return true;
        }

        // 2. Embedded JPEG thumbnail
        if (params->extractThumb != 0) {
            RawHelperProto::RawHelperResponse resp = {};
            HANDLE hPipe = INVALID_HANDLE_VALUE;
            bool ok = SendHelperRequest(cfg, initBaseReq(RawHelperProto::RAW_OP_THUMB, false), widePath, resp, hPipe);
            closeInShm();
            if (!ok) return false;

            if (resp.status == RawHelperProto::RAW_STATUS_UNSUPPORTED) {
                FinishHelperPipe(hPipe, false);
                outResult = CallOrigDecodeRaw(params, arg1, outW, outH, outMetadata);
                return true;
            }
            if (resp.status != RawHelperProto::RAW_STATUS_OK) {
                FinishHelperPipe(hPipe, false);
                outResult = kRawResultError;
                return true;
            }

            if (outMetadata) RunNativeMetadataPass(params, arg1, outMetadata);

            const bool hasShm = (resp.dataBytes > 0 && resp.shmName[0] != L'\0' && resp.dataBytes <= 0x7FFFFFFFu);
            if (hasShm) {
                wchar_t safeName[64] = {};
                wcsncpy_s(safeName, resp.shmName, _TRUNCATE);
                const DWORD thumbBytes = static_cast<DWORD>(resp.dataBytes);
                if (CallYtByteBufferResize(params, thumbBytes) == 0 && params->outThumbBuf != nullptr) {
                    HANDLE hMap = OpenFileMappingW(FILE_MAP_READ, FALSE, safeName);
                    if (hMap) {
                        const void* src = MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, thumbBytes);
                        if (src) {
                            std::memcpy(params->outThumbBuf, src, thumbBytes);
                            params->outFlip = static_cast<uint32_t>(resp.flip);
                            UnmapViewOfFile(src);
                            LogVerbosePrintf("LibRaw64 thumb JPEG \"%s\" %dx%d (%u bytes) flip=%d",
                                fileCStr, resp.outW, resp.outH,
                                static_cast<unsigned>(thumbBytes), resp.flip);
                        }
                        CloseHandle(hMap);
                    }
                }
            }
            FinishHelperPipe(hPipe, hasShm);
            if (outW) *outW = resp.origW;
            if (outH) *outH = resp.origH;
            outResult = kRawResultOk;
            return true;
        }

        // 3. Full RAW decode (runs concurrently in 64-bit helper; NO 32-bit ScopedRawDecodeLock!)
        bool forceHalfSize = false;
        for (int pass = 0; pass < 2; ++pass) {
            if (params->cancelFlag != 0) {
                closeInShm();
                outResult = kRawResultCancelled;
                return true;
            }

            RawHelperProto::RawHelperResponse resp = {};
            HANDLE hPipe = INVALID_HANDLE_VALUE;
            bool ok = SendHelperRequest(cfg, initBaseReq(RawHelperProto::RAW_OP_DECODE, forceHalfSize), widePath, resp, hPipe);
            if (!ok) {
                closeInShm();
                return false;
            }

            if (resp.status == RawHelperProto::RAW_STATUS_UNSUPPORTED) {
                closeInShm();
                FinishHelperPipe(hPipe, false);
                outResult = CallOrigDecodeRaw(params, arg1, outW, outH, outMetadata);
                return true;
            }
            if (resp.status == RawHelperProto::RAW_STATUS_OOM && !forceHalfSize && pass == 0) {
                FinishHelperPipe(hPipe, false);
                forceHalfSize = true;
                LogPrintf("LibRaw64: OOM on \"%s\" -> retrying with half_size=1", fileCStr);
                continue;
            }
            if (resp.status != RawHelperProto::RAW_STATUS_OK ||
                resp.outW <= 0 || resp.outH <= 0 || resp.shmName[0] == L'\0') {
                closeInShm();
                FinishHelperPipe(hPipe, resp.shmName[0] != L'\0');
                outResult = kRawResultError;
                return true;
            }

            if (pass == 0 && outMetadata) {
                RunNativeMetadataPass(params, arg1, outMetadata);
            }

            if (params->cancelFlag != 0) {
                closeInShm();
                FinishHelperPipe(hPipe, true);
                outResult = kRawResultCancelled;
                return true;
            }

            const uint32_t w = static_cast<uint32_t>(resp.outW);
            const uint32_t h = static_cast<uint32_t>(resp.outH);
            int resizeRc = CallYtImageResize(&params->outImg, w, h);
            if (resizeRc != 0 || params->outImg.pixels == nullptr || params->outImg.stride < w) {
                FinishHelperPipe(hPipe, true);
                if (!resp.usedHalfSize && !forceHalfSize && pass == 0) {
                    LogPrintf("LibRaw64: ytImage_Resize(%ux%u) failed on \"%s\" -> retrying with half_size=1",
                        static_cast<unsigned>(w), static_cast<unsigned>(h), fileCStr);
                    forceHalfSize = true;
                    continue;
                }
                closeInShm();
                LogPrintf("ERROR: ytImage_Resize(%ux%u) failed for \"%s\"",
                    static_cast<unsigned>(w), static_cast<unsigned>(h), fileCStr);
                outResult = kRawResultError;
                return true;
            }

            const uint64_t expectedBytes = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4ULL;
            wchar_t safeName[64] = {};
            wcsncpy_s(safeName, resp.shmName, _TRUNCATE);
            HANDLE hMap = OpenFileMappingW(FILE_MAP_READ, FALSE, safeName);
            bool copied = false;
            if (hMap) {
                const auto* srcBase = static_cast<const uint8_t*>(
                    MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, static_cast<SIZE_T>(expectedBytes)));
                if (srcBase) {
                    uint8_t* dstBase = params->outImg.pixels;
                    const uint32_t dstStride = params->outImg.stride;
                    if (dstStride == w) {
                        std::memcpy(dstBase, srcBase, static_cast<size_t>(expectedBytes));
                    } else {
                        const size_t rowBytes = static_cast<size_t>(w) * 4;
                        for (uint32_t y = 0; y < h; ++y) {
                            std::memcpy(
                                dstBase + static_cast<size_t>(y) * dstStride * 4,
                                srcBase + static_cast<size_t>(y) * rowBytes,
                                rowBytes);
                        }
                    }
                    UnmapViewOfFile(srcBase);
                    copied = true;
                }
                CloseHandle(hMap);
            }

            closeInShm();
            FinishHelperPipe(hPipe, true);

            if (!copied) {
                LogPrintf("ERROR: LibRaw64 failed to map output shared memory for \"%s\"", fileCStr);
                return false;
            }

            if (resp.usedHalfSize) {
                if (outW) *outW = resp.origW;
                if (outH) *outH = resp.origH;
            } else {
                if (outW) *outW = resp.outW;
                if (outH) *outH = resp.outH;
            }

            LogVerbosePrintf("LibRaw64 decoded \"%s\" -> %dx%d (half=%d arg1=%d) in %ums (make=\"%s\" model=\"%s\")",
                fileCStr, resp.outW, resp.outH, resp.usedHalfSize, arg1,
                resp.elapsedMs, resp.make, resp.model);
            outResult = kRawResultOk;
            return true;
        }

        closeInShm();
        return false;
    }

    int __stdcall HandleDecodeRaw(
        PicasaRawInput* params,
        int arg1,
        int* outW,
        int* outH,
        void* outMetadata) {

        if (!params || !params->stream) {
            return CallOrigDecodeRaw(params, arg1, outW, outH, outMetadata);
        }
        if (params->cancelFlag != 0) {
            return kRawResultCancelled;
        }

        const char* fileCStr = GetStreamFilenameCStr(params->stream);
        const RawConfig cfg = LoadRawConfig();

        if (g_helperAvailable && cfg.use64BitHelper) {
            int helperResult = kRawResultError;
            if (TryHandleWithHelper64(params, arg1, outW, outH, outMetadata, cfg, fileCStr, helperResult)) {
                return helperResult;
            }
            LogVerbosePrintf("LibRaw64 helper unavailable for \"%s\" -> falling back", fileCStr);
        }

        if (!g_hasLocalLibRaw) {
            return CallOrigDecodeRaw(params, arg1, outW, outH, outMetadata);
        }

        libraw_data_t* lr = g_lr.init(0);
        if (!lr) {
            LogPrintf("ERROR: libraw_init returned null for \"%s\"", fileCStr);
            return CallOrigDecodeRaw(params, arg1, outW, outH, outMetadata);
        }

        int openRc = LIBRAW_FILE_UNSUPPORTED;
        if (params->stream->memBuf != nullptr && params->stream->memSize > 0) {
            openRc = g_lr.open_buffer(lr, params->stream->memBuf, params->stream->memSize);
        } else if (fileCStr[0] != '\0') {
            std::wstring widePath = Utf8OrAnsiToWide(fileCStr);
            if (!widePath.empty()) {
                openRc = g_lr.open_wfile(lr, widePath.c_str());
            }
        }

        if (openRc != LIBRAW_SUCCESS) {
            LogVerbosePrintf("LibRaw: open failed (%s) for \"%s\" -> falling back to dcraw",
                SafeStrError(openRc), fileCStr);
            g_lr.close(lr);
            return CallOrigDecodeRaw(params, arg1, outW, outH, outMetadata);
        }

        // Read-only initial dimensions (do NOT call libraw_adjust_sizes_info_only before libraw_unpack,
        // as it advances LibRaw's progress state machine and causes LIBRAW_OUT_OF_ORDER_CALL).
        int finalW = static_cast<int>(lr->sizes.width);
        int finalH = static_cast<int>(lr->sizes.height);
        if (lr->sizes.flip & 4) {
            std::swap(finalW, finalH);
        }
        if (outW) *outW = finalW;
        if (outH) *outH = finalH;

        // Preserve Picasa's native EXIF/XMP/GPS parsing for TIFF-based RAWs without running dcraw's pixel unpacker.
        if (outMetadata != nullptr) {
            const uint8_t savedMeta = params->metadataOnly;
            const uint8_t savedThumb = params->extractThumb;
            const uint32_t savedMemPos = params->stream->memPos;
            params->metadataOnly = 1;
            params->extractThumb = 0;
            CallOrigDecodeRaw(params, arg1, nullptr, nullptr, outMetadata);
            params->metadataOnly = savedMeta;
            params->extractThumb = savedThumb;
            params->stream->memPos = savedMemPos;
            if (outW) *outW = finalW;
            if (outH) *outH = finalH;
        }

        if (params->identifyOnly != 0 || params->metadataOnly != 0) {
            g_lr.adjust_sizes_info_only(lr);
            finalW = static_cast<int>(lr->sizes.iwidth);
            finalH = static_cast<int>(lr->sizes.iheight);
            if (outW) *outW = finalW;
            if (outH) *outH = finalH;
            g_lr.close(lr);
            return kRawResultOk;
        }

        if (params->extractThumb != 0) {
            int thRc = g_lr.unpack_thumb(lr);
            if (thRc == LIBRAW_SUCCESS) {
                int err = 0;
                libraw_processed_image_t* thumb = g_lr.make_mem_thumb(lr, &err);
                if (thumb && thumb->type == LIBRAW_IMAGE_JPEG && thumb->data_size > 0) {
                    if (CallYtByteBufferResize(params, thumb->data_size) == 0 && params->outThumbBuf != nullptr) {
                        std::memcpy(params->outThumbBuf, thumb->data, thumb->data_size);
                        params->outFlip = static_cast<uint32_t>(lr->sizes.flip);
                        LogVerbosePrintf("LibRaw thumb JPEG \"%s\" %ux%u (%u bytes) flip=%d",
                            fileCStr,
                            static_cast<unsigned>(thumb->width),
                            static_cast<unsigned>(thumb->height),
                            static_cast<unsigned>(thumb->data_size),
                            lr->sizes.flip);
                    }
                }
                if (thumb) g_lr.clear_mem(thumb);
            }
            // Match Picasa/PhotoViewer dcraw (0x00467398 / 0x008CD698): when extractThumb != 0,
            // dcraw returns unrotated sensor dimensions in *outW/*outH so the caller's
            // (*outW > *outH) == (jpegW > jpegH) check triggers EXIF rotation and resets tag 0xD to 1.
            // If no JPEG thumbnail was extracted, outThumbSize stays 0 so Picasa falls through to full RAW decode.
            g_lr.adjust_sizes_info_only(lr);
            int thumbOrigW = static_cast<int>(lr->sizes.iwidth);
            int thumbOrigH = static_cast<int>(lr->sizes.iheight);
            if (lr->sizes.flip & 4) {
                std::swap(thumbOrigW, thumbOrigH);
            }
            if (outW) *outW = thumbOrigW;
            if (outH) *outH = thumbOrigH;
            g_lr.close(lr);
            return kRawResultOk;
        }

        if (params->cancelFlag != 0) {
            g_lr.close(lr);
            return kRawResultCancelled;
        }

        // Serialize heavy full-RAW decodes so concurrent Picasa worker threads do not exhaust
        // the 32-bit 2 GB virtual address space inside libraw_dcraw_process().
        ScopedRawDecodeLock decodeLock;
        if (params->cancelFlag != 0) {
            g_lr.close(lr);
            return kRawResultCancelled;
        }

        const int rawMaxDim = (finalW > finalH) ? finalW : finalH;
        const uint64_t rawPixels = static_cast<uint64_t>(finalW > 0 ? finalW : 0) *
                                   static_cast<uint64_t>(finalH > 0 ? finalH : 0);
        bool useHalfSize = cfg.halfSize ||
            (cfg.previewHalfSize && arg1 > 0 && (rawMaxDim >= arg1 * 2 || rawPixels > 12000000ULL));

        auto openFreshLibRaw = [&]() -> libraw_data_t* {
            libraw_data_t* fresh = g_lr.init(0);
            if (!fresh) return nullptr;
            int rcOpen = LIBRAW_FILE_UNSUPPORTED;
            if (params->stream->memBuf != nullptr && params->stream->memSize > 0) {
                rcOpen = g_lr.open_buffer(fresh, params->stream->memBuf, params->stream->memSize);
            } else if (fileCStr[0] != '\0') {
                std::wstring widePath = Utf8OrAnsiToWide(fileCStr);
                if (!widePath.empty()) {
                    rcOpen = g_lr.open_wfile(fresh, widePath.c_str());
                }
            }
            if (rcOpen != LIBRAW_SUCCESS) {
                g_lr.close(fresh);
                return nullptr;
            }
            return fresh;
        };

        auto runProcessPass = [&](libraw_data_t* handle, bool halfSize, int fbddMode, int demosaicQual,
                                  libraw_processed_image_t*& outImg, uint8_t outToneLut[256], bool& outHasToneLut,
                                  int& outErrCode, const char*& outStage) -> bool {
            outImg = nullptr;
            outHasToneLut = false;
            outErrCode = LIBRAW_SUCCESS;
            outStage = "";

            handle->params.use_camera_wb = cfg.useCameraWB ? 1 : 0;
            handle->params.use_auto_wb = cfg.useCameraWB ? 0 : 1;
            handle->params.output_color = 1; // sRGB
            handle->params.output_bps = 8;
            handle->params.gamm[0] = 1.0 / 2.4;
            handle->params.gamm[1] = 12.92;
            handle->params.no_auto_bright = cfg.autoBright ? 0 : 1;
            handle->params.highlight = cfg.highlightMode;
            handle->params.fbdd_noiserd = fbddMode;
            handle->params.threshold = cfg.waveletDenoise;
            handle->params.user_qual = demosaicQual;
            handle->params.half_size = halfSize ? 1 : 0;
            ConfigureLibRawExposure(handle, cfg.autoBright, cfg.exposureEV);

            int rc = g_lr.unpack(handle);
            if (rc != LIBRAW_SUCCESS) {
                outErrCode = rc;
                outStage = "unpack";
                return false;
            }
            if (params->cancelFlag != 0) {
                outErrCode = kRawResultCancelled;
                outStage = "cancelled";
                return false;
            }

            rc = g_lr.dcraw_process(handle);
            if (rc != LIBRAW_SUCCESS) {
                outErrCode = rc;
                outStage = "dcraw_process";
                return false;
            }

            int memErr = 0;
            libraw_processed_image_t* memImg = g_lr.make_mem_image(handle, &memErr);
            if (!memImg || memImg->type != LIBRAW_IMAGE_BITMAP || memImg->bits != 8 ||
                (memImg->colors != 3 && memImg->colors != 1) || memImg->width == 0 || memImg->height == 0) {
                if (memImg) g_lr.clear_mem(memImg);
                outErrCode = (memErr != 0) ? memErr : LIBRAW_UNSUFFICIENT_MEMORY;
                outStage = "make_mem_image";
                return false;
            }

            if (cfg.matchCameraLook && !cfg.autoBright) {
                if (g_lr.unpack_thumb(handle) == LIBRAW_SUCCESS) {
                    int thErr = 0;
                    libraw_processed_image_t* thumb = g_lr.make_mem_thumb(handle, &thErr);
                    if (thumb && thumb->type == LIBRAW_IMAGE_JPEG && thumb->data_size > 0) {
                        outHasToneLut = ComputeMatchedToneLutFromJpeg(
                            thumb->data, thumb->data_size,
                            memImg->data, memImg->width, memImg->height, memImg->colors,
                            outToneLut);
                    }
                    if (thumb) g_lr.clear_mem(thumb);
                }
            }

            // Release LibRaw's large 16-bit scratch image BEFORE Picasa allocates ytImage.
            if (g_lr.free_image) g_lr.free_image(handle);
            if (g_lr.recycle_datastream) g_lr.recycle_datastream(handle);

            outImg = memImg;
            return true;
        };

        // Disable FBDD's extra 16-bit buffer for half-size previews (2x2 binning already averages noise)
        // and for >28 MP full-res RAWs where peak RAM can exceed the 32-bit address space.
        const int effectiveFbdd = (useHalfSize || rawPixels > 28000000ULL) ? 0 : cfg.fbddNoiseReduction;
        const int effectiveQual = cfg.demosaicQuality;

        const ULONGLONG t0 = GetTickCount64();
        libraw_processed_image_t* img = nullptr;
        uint8_t toneLut[256] = {};
        bool hasToneLut = false;
        int failCode = LIBRAW_SUCCESS;
        const char* failStage = "";

        bool ok = runProcessPass(lr, useHalfSize, effectiveFbdd, effectiveQual, img, toneLut, hasToneLut, failCode, failStage);
        if (!ok && failCode == kRawResultCancelled) {
            g_lr.close(lr);
            return kRawResultCancelled;
        }

        // Automatic OOM fallback: close and retry once with half_size=1, fbdd=0, linear demosaic.
        if (!ok && failCode == LIBRAW_UNSUFFICIENT_MEMORY && !useHalfSize) {
            LogPrintf("LibRaw: OOM (%s) on \"%s\" (%dx%d) -> retrying with half_size=1",
                failStage, fileCStr, finalW, finalH);
            g_lr.close(lr);
            lr = openFreshLibRaw();
            if (!lr) {
                LogPrintf("ERROR: LibRaw reopen failed during OOM retry for \"%s\"", fileCStr);
                return kRawResultError;
            }
            useHalfSize = true;
            ok = runProcessPass(lr, true, 0, 0, img, toneLut, hasToneLut, failCode, failStage);
            if (!ok && failCode == kRawResultCancelled) {
                g_lr.close(lr);
                return kRawResultCancelled;
            }
        }

        if (!ok || !img) {
            LogPrintf("ERROR: LibRaw %s failed (%s) for \"%s\"", failStage, SafeStrError(failCode), fileCStr);
            g_lr.close(lr);
            return kRawResultError;
        }

        int resizeRc = CallYtImageResize(&params->outImg, img->width, img->height);
        if ((resizeRc != 0 || params->outImg.pixels == nullptr || params->outImg.stride < img->width) && !useHalfSize) {
            LogPrintf("LibRaw: ytImage_Resize(%ux%u) failed on \"%s\" -> retrying with half_size=1",
                static_cast<unsigned>(img->width), static_cast<unsigned>(img->height), fileCStr);
            g_lr.clear_mem(img);
            img = nullptr;
            g_lr.close(lr);
            lr = openFreshLibRaw();
            if (!lr) {
                return kRawResultError;
            }
            useHalfSize = true;
            if (!runProcessPass(lr, true, 0, 0, img, toneLut, hasToneLut, failCode, failStage) || !img) {
                LogPrintf("ERROR: LibRaw half-size retry %s failed (%s) for \"%s\"",
                    failStage, SafeStrError(failCode), fileCStr);
                g_lr.close(lr);
                return (failCode == kRawResultCancelled) ? kRawResultCancelled : kRawResultError;
            }
            resizeRc = CallYtImageResize(&params->outImg, img->width, img->height);
        }

        if (resizeRc != 0 || params->outImg.pixels == nullptr || params->outImg.stride < img->width) {
            LogPrintf("ERROR: ytImage_Resize(%ux%u) failed for \"%s\"",
                static_cast<unsigned>(img->width), static_cast<unsigned>(img->height), fileCStr);
            g_lr.clear_mem(img);
            g_lr.close(lr);
            return kRawResultError;
        }

        const uint32_t w = img->width;
        const uint32_t h = img->height;
        const uint32_t dstStride = params->outImg.stride;
        const uint32_t srcChannels = img->colors;
        const uint8_t* srcBase = img->data;
        uint8_t* dstBase = params->outImg.pixels;

        LensCorrectionOptions lensOpts;
        lensOpts.enable = cfg.lensCorrection;
        lensOpts.enableVignetting = cfg.lensVignetting;
        lensOpts.autoScale = cfg.lensAutoScale;
        std::wstring lensWidePath = (fileCStr[0] != '\0') ? Utf8OrAnsiToWide(fileCStr) : L"";
        lensOpts.rawFilePath = lensWidePath.empty() ? nullptr : lensWidePath.c_str();
        lensOpts.rawMemBuf = params->stream->memBuf;
        lensOpts.rawMemBytes = params->stream->memSize;

        const bool lensApplied = ApplyLensCorrectionToYtImage(
            lr, srcBase, w, h, srcChannels, dstBase, dstStride, lensOpts);

        if (!lensApplied) {
            if (srcChannels == 3) {
                for (uint32_t y = 0; y < h; ++y) {
                    const uint8_t* src = srcBase + static_cast<size_t>(y) * w * 3;
                    uint8_t* dst = dstBase + static_cast<size_t>(y) * dstStride * 4;
                    for (uint32_t x = 0; x < w; ++x) {
                        dst[0] = src[2]; // B
                        dst[1] = src[1]; // G
                        dst[2] = src[0]; // R
                        dst[3] = 0xFF;
                        src += 3;
                        dst += 4;
                    }
                }
            } else {
                for (uint32_t y = 0; y < h; ++y) {
                    const uint8_t* src = srcBase + static_cast<size_t>(y) * w;
                    uint8_t* dst = dstBase + static_cast<size_t>(y) * dstStride * 4;
                    for (uint32_t x = 0; x < w; ++x) {
                        const uint8_t g = src[x];
                        dst[0] = g;
                        dst[1] = g;
                        dst[2] = g;
                        dst[3] = 0xFF;
                        dst += 4;
                    }
                }
            }
        }

        if (hasToneLut) {
            ApplyToneLutToBgrx(dstBase, w, h, dstStride, toneLut);
        }

        // Preserve true full-resolution dimensions in Properties/aspect ratio when decoded at half size.
        if (useHalfSize) {
            if (outW) *outW = finalW;
            if (outH) *outH = finalH;
        } else {
            if (outW) *outW = static_cast<int>(w);
            if (outH) *outH = static_cast<int>(h);
        }

        const ULONGLONG elapsedMs = GetTickCount64() - t0;
        LogVerbosePrintf("LibRaw decoded \"%s\" -> %ux%u (half=%d arg1=%d) in %llums (make=\"%s\" model=\"%s\")",
            fileCStr,
            static_cast<unsigned>(w),
            static_cast<unsigned>(h),
            useHalfSize ? 1 : 0,
            arg1,
            static_cast<unsigned long long>(elapsedMs),
            lr->idata.make,
            lr->idata.model);

        g_lr.clear_mem(img);
        g_lr.close(lr);
        return kRawResultOk;
    }

    // Hook thunk for DecodeRawWithDcraw:
    // EAX=params, [ESP+4]=arg1, [ESP+8]=outW, [ESP+0xC]=outH, [ESP+0x10]=outMetadata, caller cleans 0x10.
    __declspec(naked) void Hook_DecodeRaw() {
        __asm {
            push ecx
            push edx
            push dword ptr [esp + 0x18]
            push dword ptr [esp + 0x18]
            push dword ptr [esp + 0x18]
            push dword ptr [esp + 0x18]
            push eax
            call HandleDecodeRaw
            pop edx
            pop ecx
            ret
        }
    }

    int __stdcall RemapPvFileTypeResult(const char* path, int origType) {
        if (origType <= 0 && path && path[0]) {
            const char* dot = std::strrchr(path, '.');
            if (dot) {
                static const char* const kExtraRawExts[] = {
                    ".ori", ".cr3", ".rwl", ".iiq", ".gpr", ".fff"
                };
                for (const char* ext : kExtraRawExts) {
                    if (_stricmp(dot, ext) == 0) {
                        return 18; // RAW image type
                    }
                }
            }
        }
        return origType;
    }

    // Hook thunk for PicasaPhotoViewer GetFileTypeFromFilename (0x0052CA00):
    // Custom WPO: EDX = const char* path, returns int fileType in EAX.
    __declspec(naked) void Hook_PvGetFileTypeFromFilename() {
        __asm {
            push ebx
            push ecx
            push edx
            mov ebx, edx
            call dword ptr [g_origPvGetFileType]
            push eax
            push ebx
            call RemapPvFileTypeResult
            pop edx
            pop ecx
            pop ebx
            ret
        }
    }

    bool InstallRawDecodeHookAt(
        const char* hostLabel,
        uintptr_t base,
        uintptr_t rvaDecode,
        uintptr_t rvaImgResize,
        uintptr_t rvaBufResize) {
        g_helperAvailable = DetectHelper64();
        g_hasLocalLibRaw = LoadLibRawDll();

        if (!g_helperAvailable && !g_hasLocalLibRaw) {
            g_libRawActive = false;
            return false;
        }

        const uintptr_t addrDecode = base + rvaDecode;
        const uintptr_t addrImgRes = base + rvaImgResize;
        const uintptr_t addrBufRes = base + rvaBufResize;

        bool sigOk = true;
        sigOk &= VerifySig("DecodeRawWithDcraw",  addrDecode, kSig_DecodeRaw,          sizeof(kSig_DecodeRaw));
        sigOk &= VerifySig("ytImage_Resize",      addrImgRes, kSig_YtImageResize,      sizeof(kSig_YtImageResize));
        sigOk &= VerifySig("ytByteBuffer_Resize", addrBufRes, kSig_YtByteBufferResize, sizeof(kSig_YtByteBufferResize));

        if (!sigOk) {
            LogPrintf("ERROR: Aborting LibRaw hook for %s due to signature mismatch; leaving legacy dcraw active",
                hostLabel);
            g_libRawActive = false;
            return false;
        }

        g_addrYtImageResize = addrImgRes;
        g_addrYtByteBufferResize = addrBufRes;

        MH_STATUS st = MH_CreateHook(
            reinterpret_cast<LPVOID>(addrDecode),
            reinterpret_cast<void*>(&Hook_DecodeRaw),
            &g_origDecodeRaw);
        if (st != MH_OK) {
            LogPrintf("ERROR: MH_CreateHook(DecodeRawWithDcraw @ 0x%08X) failed for %s: %s",
                static_cast<unsigned>(addrDecode), hostLabel, MH_StatusToString(st));
            g_libRawActive = false;
            return false;
        }

        g_libRawActive = true;
        LogVerbosePrintf("Hooked %s DecodeRawWithDcraw @ 0x%08X -> LibRaw (helper64=%d, local32=%d)",
            hostLabel, static_cast<unsigned>(addrDecode), g_helperAvailable ? 1 : 0, g_hasLocalLibRaw ? 1 : 0);
        return true;
    }
} // namespace

bool IsLibRawActive() {
    return g_libRawActive;
}

void GetRawEngineStatus(bool& outHelper64, bool& outLocal32, bool& outActive) {
    outHelper64 = g_helperAvailable;
    outLocal32 = g_hasLocalLibRaw;
    outActive = g_libRawActive;
}

void ShutdownPicasaRawHelper() {
    if (!g_helperCsInitialized) return;
    EnterCriticalSection(&g_helperCs);
    CloseHelperHandlesLocked();
    LeaveCriticalSection(&g_helperCs);
}

bool InstallPicasaRawHook(uintptr_t picasaBase) {
    return InstallRawDecodeHookAt(
        "Picasa3",
        picasaBase,
        kRva_DecodeRaw,
        kRva_YtImageResize,
        kRva_YtByteBufferResize);
}

bool InstallPhotoViewerRawHooks(uintptr_t photoViewerBase) {
    if (!InstallRawDecodeHookAt(
            "PicasaPhotoViewer",
            photoViewerBase,
            kPvRva_DecodeRaw,
            kPvRva_YtImageResize,
            kPvRva_YtByteBufferResize)) {
        return false;
    }

    const uintptr_t addrGetType = photoViewerBase + kPvRva_GetFileTypeFromFilename;
    if (VerifySig("PvGetFileTypeFromFilename", addrGetType,
                  kSig_PvGetFileTypeFromFilename, sizeof(kSig_PvGetFileTypeFromFilename))) {
        MH_STATUS st = MH_CreateHook(
            reinterpret_cast<LPVOID>(addrGetType),
            reinterpret_cast<void*>(&Hook_PvGetFileTypeFromFilename),
            &g_origPvGetFileType);
        if (st != MH_OK) {
            LogPrintf("ERROR: MH_CreateHook(PvGetFileTypeFromFilename @ 0x%08X) failed: %s",
                static_cast<unsigned>(addrGetType), MH_StatusToString(st));
        } else {
            LogVerbosePrintf("Hooked PicasaPhotoViewer GetFileTypeFromFilename @ 0x%08X -> extra RAW extensions",
                static_cast<unsigned>(addrGetType));
        }
    }

    return true;
}
