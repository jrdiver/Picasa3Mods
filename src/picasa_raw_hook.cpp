#define WIN32_LEAN_AND_MEAN
#include <windows.h>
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
#include "log.h"

namespace {
    // Verified RVAs for Picasa 3.9.141.259 (ImageBase = 0x00400000, ASLR = False)
    constexpr uintptr_t kRva_DecodeRaw          = 0x004CFEB0; // VA 0x008CFEB0
    constexpr uintptr_t kRva_YtImageResize      = 0x005A9C90; // VA 0x009A9C90
    constexpr uintptr_t kRva_YtByteBufferResize = 0x005BD220; // VA 0x009BD220

    constexpr uint8_t kSig_DecodeRaw[8]          = { 0x83, 0xEC, 0x10, 0x53, 0x56, 0x57, 0x8B, 0xF8 };
    constexpr uint8_t kSig_YtImageResize[8]      = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x83, 0xEC };
    constexpr uint8_t kSig_YtByteBufferResize[8] = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x53, 0x56 };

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
    bool g_libRawActive = false;
    void* g_origDecodeRaw = nullptr;
    uintptr_t g_addrYtImageResize = 0;
    uintptr_t g_addrYtByteBufferResize = 0;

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
        int highlightMode = 2;
        int fbddNoiseReduction = 1;
        float waveletDenoise = 0.0f;
        int demosaicQuality = 2;
        bool halfSize = false;
        bool previewHalfSize = true;
        bool lensCorrection = true;
        bool lensVignetting = true;
        bool lensAutoScale = true;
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
            std::wstring primary = std::wstring(localAppData, len) + L"\\PicasaVideoMod\\PicasaVideoMod.ini";
            if (FileExistsW(primary)) return primary;
        }
        std::wstring exeDir = GetExeDir();
        if (!exeDir.empty()) {
            std::wstring fallback = exeDir + L"\\PicasaVideoMod.ini";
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
        cfg.highlightMode = static_cast<int>(GetPrivateProfileIntW(L"Raw", L"HighlightMode", 2, ini.c_str()));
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

        std::wstring candMod = exeDir + L"\\mods\\raw\\libraw.dll";
        std::wstring candRoot = exeDir + L"\\libraw.dll";
        std::wstring dllPath;
        if (FileExistsW(candMod)) {
            dllPath = candMod;
        } else if (FileExistsW(candRoot)) {
            dllPath = candRoot;
        } else {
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
                        g_lr.clear_mem(thumb);
                        g_lr.adjust_sizes_info_only(lr);
                        if (outW) *outW = static_cast<int>(lr->sizes.iwidth);
                        if (outH) *outH = static_cast<int>(lr->sizes.iheight);
                        g_lr.close(lr);
                        return kRawResultOk;
                    }
                }
                if (thumb) g_lr.clear_mem(thumb);
            }
            // No JPEG thumbnail available; leave outThumbSize == 0 so Picasa falls through to full RAW decode.
            g_lr.adjust_sizes_info_only(lr);
            if (outW) *outW = static_cast<int>(lr->sizes.iwidth);
            if (outH) *outH = static_cast<int>(lr->sizes.iheight);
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

        const RawConfig cfg = LoadRawConfig();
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
                                  libraw_processed_image_t*& outImg, int& outErrCode, const char*& outStage) -> bool {
            outImg = nullptr;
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
        int failCode = LIBRAW_SUCCESS;
        const char* failStage = "";

        bool ok = runProcessPass(lr, useHalfSize, effectiveFbdd, effectiveQual, img, failCode, failStage);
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
            ok = runProcessPass(lr, true, 0, 0, img, failCode, failStage);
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
            if (!runProcessPass(lr, true, 0, 0, img, failCode, failStage) || !img) {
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

    // Hook thunk for DecodeRawWithDcraw (0x008CFEB0):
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
} // namespace

bool IsLibRawActive() {
    return g_libRawActive;
}

bool InstallPicasaRawHook(uintptr_t picasaBase) {
    if (!LoadLibRawDll()) {
        g_libRawActive = false;
        return false;
    }

    const uintptr_t addrDecode = picasaBase + kRva_DecodeRaw;
    const uintptr_t addrImgRes = picasaBase + kRva_YtImageResize;
    const uintptr_t addrBufRes = picasaBase + kRva_YtByteBufferResize;

    bool sigOk = true;
    sigOk &= VerifySig("DecodeRawWithDcraw",  addrDecode, kSig_DecodeRaw,          sizeof(kSig_DecodeRaw));
    sigOk &= VerifySig("ytImage_Resize",      addrImgRes, kSig_YtImageResize,      sizeof(kSig_YtImageResize));
    sigOk &= VerifySig("ytByteBuffer_Resize", addrBufRes, kSig_YtByteBufferResize, sizeof(kSig_YtByteBufferResize));

    if (!sigOk) {
        LogPrintf("ERROR: Aborting LibRaw hook due to signature mismatch; leaving legacy dcraw active");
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
        LogPrintf("ERROR: MH_CreateHook(DecodeRawWithDcraw @ 0x%08X) failed: %s",
            static_cast<unsigned>(addrDecode), MH_StatusToString(st));
        g_libRawActive = false;
        return false;
    }

    g_libRawActive = true;
    LogVerbosePrintf("Hooked DecodeRawWithDcraw @ 0x%08X -> LibRaw 0.22.3", static_cast<unsigned>(addrDecode));
    return true;
}
