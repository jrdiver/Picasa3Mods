#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <malloc.h>
#include <string>
#include <utility>
#include <vector>

#define LIBRAW_NODLL
#include "libraw/libraw.h"

#include "lens_correction.h"
#include "raw_tone_match.h"
#include "log.h"
#include "raw_helper_protocol.h"

namespace {

// LibRaw C API function pointer types
using FnLibRawInit              = libraw_data_t* (__cdecl*)(unsigned int flags);
using FnLibRawOpenWFile         = int (__cdecl*)(libraw_data_t*, const wchar_t*);
using FnLibRawOpenBuffer        = int (__cdecl*)(libraw_data_t*, const void*, size_t);
using FnLibRawAdjustSizesInfo   = int (__cdecl*)(libraw_data_t*);
using FnLibRawUnpack            = int (__cdecl*)(libraw_data_t*);
using FnLibRawDcrawProcess      = int (__cdecl*)(libraw_data_t*);
using FnLibRawMakeMemImage      = libraw_processed_image_t* (__cdecl*)(libraw_data_t*, int* errc);
using FnLibRawUnpackThumb       = int (__cdecl*)(libraw_data_t*);
using FnLibRawMakeMemThumb      = libraw_processed_image_t* (__cdecl*)(libraw_data_t*, int* errc);
using FnLibRawClearMem          = void (__cdecl*)(libraw_processed_image_t*);
using FnLibRawFreeImage         = void (__cdecl*)(libraw_data_t*);
using FnLibRawRecycleDatastream = void (__cdecl*)(libraw_data_t*);
using FnLibRawClose             = void (__cdecl*)(libraw_data_t*);
using FnLibRawStrError          = const char* (__cdecl*)(int errorcode);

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
    FnLibRawFreeImage         free_image = nullptr;         // optional
    FnLibRawRecycleDatastream recycle_datastream = nullptr; // optional
    FnLibRawClose             close = nullptr;
    FnLibRawStrError          strerror = nullptr;
};

struct HelperOptions {
    DWORD        parentPid = 0;
    std::wstring pipeName;
    uint32_t     idleExitSeconds = 60;
    int32_t      maxConcurrent = 3;
};

LibRawApi g_lr;
std::wstring g_pipeName;
HANDLE g_shutdownEvent = nullptr;
std::atomic<bool> g_shutdown{ false };
std::atomic<int64_t> g_activeRequests{ 0 };
std::atomic<ULONGLONG> g_lastActivityTick{ 0 };
std::atomic<bool> g_trimmedSinceLastReq{ false };
std::atomic<uint64_t> g_shmSeq{ 1 };

// Bounded concurrency slot manager for heavy RAW decodes.
// Normal RAWs (<= 35 MP) acquire 1 slot; huge RAWs (> 35 MP) acquire all slots.
CRITICAL_SECTION g_slotCs;
CONDITION_VARIABLE g_slotCv;
int32_t g_maxSlots = 3;
int32_t g_usedSlots = 0;

struct ScopedSlots {
    int32_t count = 0;
    explicit ScopedSlots(int32_t need) {
        if (need <= 0) return;
        if (need > g_maxSlots) need = g_maxSlots;
        EnterCriticalSection(&g_slotCs);
        while (g_usedSlots + need > g_maxSlots && !g_shutdown.load(std::memory_order_acquire)) {
            SleepConditionVariableCS(&g_slotCv, &g_slotCs, 200);
        }
        if (!g_shutdown.load(std::memory_order_acquire)) {
            g_usedSlots += need;
            count = need;
        }
        LeaveCriticalSection(&g_slotCs);
    }
    ~ScopedSlots() {
        Release();
    }
    void Release() {
        if (count <= 0) return;
        EnterCriticalSection(&g_slotCs);
        g_usedSlots -= count;
        if (g_usedSlots < 0) g_usedSlots = 0;
        count = 0;
        WakeAllConditionVariable(&g_slotCv);
        LeaveCriticalSection(&g_slotCs);
    }
    bool Acquired() const { return count > 0; }
    ScopedSlots(const ScopedSlots&) = delete;
    ScopedSlots& operator=(const ScopedSlots&) = delete;
};

std::wstring GetExeDirW() {
    wchar_t buf[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return L"";
    std::wstring p(buf, len);
    size_t pos = p.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"" : p.substr(0, pos);
}

bool FileExistsW(const std::wstring& path) {
    if (path.empty()) return false;
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

template <typename T>
bool ResolveProc(HMODULE hMod, const char* name, T& outFn) {
    outFn = reinterpret_cast<T>(GetProcAddress(hMod, name));
    if (!outFn) {
        LogPrintf("Helper ERROR: LibRaw export missing: %s", name);
        return false;
    }
    return true;
}

bool LoadLibRaw64() {
    std::wstring exeDir = GetExeDirW();
    if (exeDir.empty()) return false;

    std::wstring dllPath = exeDir + L"\\libraw.dll";
    if (!FileExistsW(dllPath)) {
        LogPrintfW(L"Helper ERROR: libraw.dll not found at %s", dllPath.c_str());
        return false;
    }

    HMODULE hMod = LoadLibraryExW(dllPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!hMod) {
        LogPrintfW(L"Helper ERROR: LoadLibraryExW(%s) failed (err=%lu)", dllPath.c_str(), GetLastError());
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
    api.free_image = reinterpret_cast<FnLibRawFreeImage>(GetProcAddress(hMod, "libraw_free_image"));
    api.recycle_datastream = reinterpret_cast<FnLibRawRecycleDatastream>(GetProcAddress(hMod, "libraw_recycle_datastream"));

    if (!ok) {
        FreeLibrary(hMod);
        return false;
    }

    g_lr = api;
    LogPrintfW(L"Helper loaded 64-bit LibRaw: %s (free_image=%d, recycle_datastream=%d)",
        dllPath.c_str(), api.free_image ? 1 : 0, api.recycle_datastream ? 1 : 0);
    return true;
}

const char* SafeStrError(int code) {
    return g_lr.strerror ? g_lr.strerror(code) : "unknown";
}

// Quote-aware command line splitter (zero shell32 dependency).
std::vector<std::wstring> SplitCmdLine(const wchar_t* cmdLine) {
    std::vector<std::wstring> args;
    if (!cmdLine) return args;
    const wchar_t* p = cmdLine;
    while (*p) {
        while (*p == L' ' || *p == L'\t') ++p;
        if (!*p) break;
        std::wstring token;
        bool inQuotes = false;
        while (*p) {
            if (*p == L'"') {
                inQuotes = !inQuotes;
                ++p;
            } else if (!inQuotes && (*p == L' ' || *p == L'\t')) {
                break;
            } else {
                token.push_back(*p++);
            }
        }
        args.push_back(std::move(token));
    }
    return args;
}

HelperOptions ParseOptions(const wchar_t* cmdLine) {
    HelperOptions opts;
    auto args = SplitCmdLine(cmdLine);
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == L"--parent-pid" && i + 1 < args.size()) {
            opts.parentPid = static_cast<DWORD>(wcstoul(args[++i].c_str(), nullptr, 10));
        } else if (args[i] == L"--pipe" && i + 1 < args.size()) {
            opts.pipeName = args[++i];
        } else if (args[i] == L"--idle-exit" && i + 1 < args.size()) {
            opts.idleExitSeconds = static_cast<uint32_t>(wcstoul(args[++i].c_str(), nullptr, 10));
        } else if (args[i] == L"--max-concurrent" && i + 1 < args.size()) {
            opts.maxConcurrent = static_cast<int32_t>(wcstol(args[++i].c_str(), nullptr, 10));
        }
    }
    if (opts.maxConcurrent < 1) opts.maxConcurrent = 1;
    if (opts.maxConcurrent > 8) opts.maxConcurrent = 8;
    return opts;
}

// Overlapped exact read/write helpers for FILE_FLAG_OVERLAPPED named pipes.
bool PipeReadExactOv(HANDLE hPipe, HANDLE hEvent, void* buf, DWORD bytes, DWORD timeoutMs) {
    auto* dst = static_cast<uint8_t*>(buf);
    DWORD total = 0;
    while (total < bytes) {
        ResetEvent(hEvent);
        OVERLAPPED ov = {};
        ov.hEvent = hEvent;
        DWORD got = 0;
        BOOL ok = ReadFile(hPipe, dst + total, bytes - total, &got, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                return false;
            }
            HANDLE waitHandles[2] = { hEvent, g_shutdownEvent };
            DWORD wr = WaitForMultipleObjects(2, waitHandles, FALSE, timeoutMs);
            if (wr != WAIT_OBJECT_0) {
                CancelIo(hPipe);
                DWORD dummy = 0;
                GetOverlappedResult(hPipe, &ov, &dummy, TRUE);
                return false;
            }
            if (!GetOverlappedResult(hPipe, &ov, &got, FALSE)) {
                return false;
            }
        }
        if (got == 0) return false;
        total += got;
    }
    return true;
}

bool PipeWriteExactOv(HANDLE hPipe, HANDLE hEvent, const void* buf, DWORD bytes, DWORD timeoutMs) {
    const auto* src = static_cast<const uint8_t*>(buf);
    DWORD total = 0;
    while (total < bytes) {
        ResetEvent(hEvent);
        OVERLAPPED ov = {};
        ov.hEvent = hEvent;
        DWORD sent = 0;
        BOOL ok = WriteFile(hPipe, src + total, bytes - total, &sent, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                return false;
            }
            HANDLE waitHandles[2] = { hEvent, g_shutdownEvent };
            DWORD wr = WaitForMultipleObjects(2, waitHandles, FALSE, timeoutMs);
            if (wr != WAIT_OBJECT_0) {
                CancelIo(hPipe);
                DWORD dummy = 0;
                GetOverlappedResult(hPipe, &ov, &dummy, TRUE);
                return false;
            }
            if (!GetOverlappedResult(hPipe, &ov, &sent, FALSE)) {
                return false;
            }
        }
        if (sent == 0) return false;
        total += sent;
    }
    return true;
}

void TrimIdleMemory() {
    _heapmin();

    DWORD heapCount = GetProcessHeaps(0, nullptr);
    if (heapCount > 0) {
        std::vector<HANDLE> heaps(heapCount);
        DWORD got = GetProcessHeaps(heapCount, heaps.data());
        for (DWORD i = 0; i < got; ++i) {
            HeapCompact(heaps[i], 0);
        }
    }

    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
    LogVerbosePrintf("Helper trimmed idle memory (_heapmin + HeapCompact + working set trim)");
}

void MakeShmName(wchar_t outName[64]) {
    uint64_t seq = g_shmSeq.fetch_add(1, std::memory_order_relaxed);
    swprintf_s(outName, 64, L"Local\\PicasaRaw64_%lu_%llu",
        static_cast<unsigned long>(GetCurrentProcessId()),
        static_cast<unsigned long long>(seq));
}

struct ScopedInputShm {
    HANDLE hMap = nullptr;
    const void* view = nullptr;

    void Release() {
        if (view != nullptr) {
            UnmapViewOfFile(view);
            view = nullptr;
        }
        if (hMap != nullptr) {
            CloseHandle(hMap);
            hMap = nullptr;
        }
    }

    ~ScopedInputShm() {
        Release();
    }

    ScopedInputShm() = default;
    ScopedInputShm(const ScopedInputShm&) = delete;
    ScopedInputShm& operator=(const ScopedInputShm&) = delete;
};

int OpenLibRawFromRequest(
    libraw_data_t* lr,
    const RawHelperProto::RawHelperRequest& req,
    const std::wstring& path,
    ScopedInputShm& outInShm) {
    if (req.inMemBytes > 0 && req.inShmName[0] != L'\0') {
        wchar_t safeName[64] = {};
        wcsncpy_s(safeName, req.inShmName, _TRUNCATE);
        HANDLE hIn = OpenFileMappingW(FILE_MAP_READ, FALSE, safeName);
        if (!hIn) {
            return LIBRAW_FILE_UNSUPPORTED;
        }
        const void* ptr = MapViewOfFile(hIn, FILE_MAP_READ, 0, 0, static_cast<SIZE_T>(req.inMemBytes));
        if (!ptr) {
            CloseHandle(hIn);
            return LIBRAW_UNSUFFICIENT_MEMORY;
        }
        // libraw_open_buffer keeps a raw pointer to ptr; caller must keep outInShm mapped
        // through unpack / unpack_thumb / dcraw_process / libraw_close.
        outInShm.hMap = hIn;
        outInShm.view = ptr;
        int rc = g_lr.open_buffer(lr, ptr, static_cast<size_t>(req.inMemBytes));
        if (rc != LIBRAW_SUCCESS) {
            outInShm.Release();
        }
        return rc;
    }

    if (!path.empty()) {
        return g_lr.open_wfile(lr, path.c_str());
    }
    return LIBRAW_FILE_UNSUPPORTED;
}

void ConvertRgbToBgrx(
    const uint8_t* srcBase,
    uint32_t w,
    uint32_t h,
    uint32_t srcChannels,
    uint8_t* dstBase) {
    if (srcChannels == 3) {
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t* src = srcBase + static_cast<size_t>(y) * w * 3;
            uint8_t* dst = dstBase + static_cast<size_t>(y) * w * 4;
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
            uint8_t* dst = dstBase + static_cast<size_t>(y) * w * 4;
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

void HandleClientRequest(HANDLE hPipe) {
    HANDLE hIoEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!hIoEvent) {
        FlushFileBuffers(hPipe);
        DisconnectNamedPipe(hPipe);
        CloseHandle(hPipe);
        return;
    }

    RawHelperProto::RawHelperRequest req = {};
    if (!PipeReadExactOv(hPipe, hIoEvent, &req, sizeof(req), 15000)) {
        CloseHandle(hIoEvent);
        DisconnectNamedPipe(hPipe);
        CloseHandle(hPipe);
        return;
    }

    RawHelperProto::RawHelperResponse resp = {};
    resp.magic = RawHelperProto::kMagic;
    resp.version = RawHelperProto::kVersion;
    resp.status = RawHelperProto::RAW_STATUS_ERROR;
    resp.helperPid = GetCurrentProcessId();

    if (req.magic != RawHelperProto::kMagic || req.version != RawHelperProto::kVersion ||
        req.pathChars > RawHelperProto::kMaxPathChars) {
        PipeWriteExactOv(hPipe, hIoEvent, &resp, sizeof(resp), 5000);
        CloseHandle(hIoEvent);
        DisconnectNamedPipe(hPipe);
        CloseHandle(hPipe);
        return;
    }

    std::wstring path;
    if (req.pathChars > 0) {
        path.resize(req.pathChars);
        const DWORD pathBytes = req.pathChars * sizeof(wchar_t);
        if (!PipeReadExactOv(hPipe, hIoEvent, &path[0], pathBytes, 15000)) {
            CloseHandle(hIoEvent);
            DisconnectNamedPipe(hPipe);
            CloseHandle(hPipe);
            return;
        }
    }

    const ULONGLONG t0 = GetTickCount64();

    if (req.op == RawHelperProto::RAW_OP_PING) {
        resp.status = RawHelperProto::RAW_STATUS_OK;
        PipeWriteExactOv(hPipe, hIoEvent, &resp, sizeof(resp), 5000);
        CloseHandle(hIoEvent);
        FlushFileBuffers(hPipe);
        DisconnectNamedPipe(hPipe);
        CloseHandle(hPipe);
        return;
    }

    if (req.op == RawHelperProto::RAW_OP_SHUTDOWN) {
        resp.status = RawHelperProto::RAW_STATUS_OK;
        PipeWriteExactOv(hPipe, hIoEvent, &resp, sizeof(resp), 5000);
        CloseHandle(hIoEvent);
        FlushFileBuffers(hPipe);
        DisconnectNamedPipe(hPipe);
        CloseHandle(hPipe);
        g_shutdown.store(true, std::memory_order_release);
        if (g_shutdownEvent) SetEvent(g_shutdownEvent);
        return;
    }

    libraw_data_t* lr = g_lr.init(0);
    if (!lr) {
        resp.status = RawHelperProto::RAW_STATUS_OOM;
        resp.librawErr = LIBRAW_UNSUFFICIENT_MEMORY;
        PipeWriteExactOv(hPipe, hIoEvent, &resp, sizeof(resp), 5000);
        CloseHandle(hIoEvent);
        DisconnectNamedPipe(hPipe);
        CloseHandle(hPipe);
        return;
    }

    ScopedInputShm inShm;
    std::wstring displayName = path;
    if (displayName.empty() && req.inMemBytes > 0) {
        wchar_t memLabel[64] = {};
        swprintf_s(memLabel, L"<mem:%llu bytes>", static_cast<unsigned long long>(req.inMemBytes));
        displayName = memLabel;
    }

    int openRc = OpenLibRawFromRequest(lr, req, path, inShm);
    if (openRc != LIBRAW_SUCCESS) {
        LogVerbosePrintf("Helper: open failed (%s) for \"%ls\"", SafeStrError(openRc), displayName.c_str());
        g_lr.close(lr);
        inShm.Release();
        resp.status = RawHelperProto::RAW_STATUS_UNSUPPORTED;
        resp.librawErr = openRc;
        PipeWriteExactOv(hPipe, hIoEvent, &resp, sizeof(resp), 5000);
        CloseHandle(hIoEvent);
        FlushFileBuffers(hPipe);
        DisconnectNamedPipe(hPipe);
        CloseHandle(hPipe);
        return;
    }

    int origW = static_cast<int>(lr->sizes.width);
    int origH = static_cast<int>(lr->sizes.height);
    if (lr->sizes.flip & 4) {
        std::swap(origW, origH);
    }
    resp.origW = origW;
    resp.origH = origH;
    resp.flip = lr->sizes.flip;
    strncpy_s(resp.make, lr->idata.make, _TRUNCATE);
    strncpy_s(resp.model, lr->idata.model, _TRUNCATE);

    HANDLE hOutShm = nullptr;

    if (req.op == RawHelperProto::RAW_OP_IDENTIFY) {
        g_lr.adjust_sizes_info_only(lr);
        resp.origW = static_cast<int>(lr->sizes.iwidth);
        resp.origH = static_cast<int>(lr->sizes.iheight);
        resp.outW = resp.origW;
        resp.outH = resp.origH;
        resp.flip = lr->sizes.flip;
        resp.status = RawHelperProto::RAW_STATUS_OK;
        g_lr.close(lr);
    } else if (req.op == RawHelperProto::RAW_OP_THUMB) {
        int thRc = g_lr.unpack_thumb(lr);
        if (thRc == LIBRAW_SUCCESS) {
            int err = 0;
            libraw_processed_image_t* thumb = g_lr.make_mem_thumb(lr, &err);
            if (thumb && thumb->type == LIBRAW_IMAGE_JPEG && thumb->data_size > 0) {
                wchar_t shmName[64] = {};
                MakeShmName(shmName);
                const uint64_t bytes = thumb->data_size;
                hOutShm = CreateFileMappingW(
                    INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                    static_cast<DWORD>(bytes >> 32),
                    static_cast<DWORD>(bytes & 0xFFFFFFFFu),
                    shmName);
                if (hOutShm) {
                    void* dst = MapViewOfFile(hOutShm, FILE_MAP_WRITE, 0, 0, static_cast<SIZE_T>(bytes));
                    if (dst) {
                        std::memcpy(dst, thumb->data, static_cast<size_t>(bytes));
                        UnmapViewOfFile(dst);
                        wcsncpy_s(resp.shmName, shmName, _TRUNCATE);
                        resp.dataBytes = bytes;
                        resp.outW = static_cast<int>(thumb->width);
                        resp.outH = static_cast<int>(thumb->height);
                        resp.flip = lr->sizes.flip;
                    } else {
                        CloseHandle(hOutShm);
                        hOutShm = nullptr;
                    }
                }
            }
            if (thumb) g_lr.clear_mem(thumb);
        }
        g_lr.adjust_sizes_info_only(lr);
        // Match Picasa/PhotoViewer dcraw (0x00467398 / 0x008CD698): when extractThumb != 0,
        // dcraw returns unrotated sensor dimensions in *outW/*outH so the caller's
        // (*outW > *outH) == (jpegW > jpegH) check triggers EXIF rotation and resets tag 0xD to 1.
        int thumbOrigW = static_cast<int>(lr->sizes.iwidth);
        int thumbOrigH = static_cast<int>(lr->sizes.iheight);
        if (lr->sizes.flip & 4) {
            std::swap(thumbOrigW, thumbOrigH);
        }
        resp.origW = thumbOrigW;
        resp.origH = thumbOrigH;
        resp.status = RawHelperProto::RAW_STATUS_OK;
        g_lr.close(lr);
    } else if (req.op == RawHelperProto::RAW_OP_DECODE) {
        const bool useCameraWB     = (req.flags & RawHelperProto::RAW_FLAG_USE_CAMERA_WB) != 0;
        const bool autoBright      = (req.flags & RawHelperProto::RAW_FLAG_AUTO_BRIGHT) != 0;
        const bool halfSizeCfg     = (req.flags & RawHelperProto::RAW_FLAG_HALF_SIZE) != 0;
        const bool previewHalfSize = (req.flags & RawHelperProto::RAW_FLAG_PREVIEW_HALF) != 0;
        const bool forceHalfSize   = (req.flags & RawHelperProto::RAW_FLAG_FORCE_HALF_SIZE) != 0;
        const bool lensCorr        = (req.flags & RawHelperProto::RAW_FLAG_LENS_CORRECTION) != 0;
        const bool lensVig         = (req.flags & RawHelperProto::RAW_FLAG_LENS_VIGNETTING) != 0;
        const bool lensAutoScale   = (req.flags & RawHelperProto::RAW_FLAG_LENS_AUTO_SCALE) != 0;
        const bool matchCameraLook = (req.flags & RawHelperProto::RAW_FLAG_MATCH_CAMERA_LOOK) != 0;

        const int rawMaxDim = (origW > origH) ? origW : origH;
        const uint64_t rawPixels = static_cast<uint64_t>(origW > 0 ? origW : 0) *
                                   static_cast<uint64_t>(origH > 0 ? origH : 0);
        const bool useHalfSize = forceHalfSize || halfSizeCfg ||
            (previewHalfSize && req.arg1 > 0 && (rawMaxDim >= req.arg1 * 2 || rawPixels > 12000000ULL));

        // Huge full-res RAWs (>35 MP, e.g., OM-5 II 80.9 MP High-Res .ORF) run solo to bound peak RAM.
        const int32_t neededSlots = (rawPixels > 35000000ULL && !useHalfSize) ? g_maxSlots : 1;
        ScopedSlots slotGuard(neededSlots);
        if (!slotGuard.Acquired()) {
            g_lr.close(lr);
            inShm.Release();
            resp.status = RawHelperProto::RAW_STATUS_ERROR;
            PipeWriteExactOv(hPipe, hIoEvent, &resp, sizeof(resp), 5000);
            CloseHandle(hIoEvent);
            DisconnectNamedPipe(hPipe);
            CloseHandle(hPipe);
            return;
        }

        // In 64-bit we have headroom to keep FBDD enabled on full-res RAWs even >28 MP.
        // Still disable on half-size previews where 2x2 binning already reduces noise.
        const int effectiveFbdd = useHalfSize ? 0 : std::clamp(req.fbddNoiseReduction, 0, 2);

        lr->params.use_camera_wb = useCameraWB ? 1 : 0;
        lr->params.use_auto_wb = useCameraWB ? 0 : 1;
        lr->params.output_color = 1; // sRGB
        lr->params.output_bps = 8;
        lr->params.gamm[0] = 1.0 / 2.4;
        lr->params.gamm[1] = 12.92;
        lr->params.no_auto_bright = autoBright ? 0 : 1;
        lr->params.highlight = std::clamp(req.highlightMode, 0, 9);
        lr->params.fbdd_noiserd = effectiveFbdd;
        lr->params.threshold = (req.waveletDenoise > 0.0f) ? req.waveletDenoise : 0.0f;
        lr->params.user_qual = std::clamp(req.demosaicQuality, 0, 12);
        lr->params.half_size = useHalfSize ? 1 : 0;
        ConfigureLibRawExposure(lr, autoBright, req.exposureEV);

        int rc = g_lr.unpack(lr);
        if (rc != LIBRAW_SUCCESS) {
            resp.status = (rc == LIBRAW_UNSUFFICIENT_MEMORY)
                ? RawHelperProto::RAW_STATUS_OOM
                : RawHelperProto::RAW_STATUS_ERROR;
            resp.librawErr = rc;
            LogPrintf("Helper ERROR: libraw_unpack failed (%s) for \"%ls\"", SafeStrError(rc), displayName.c_str());
            g_lr.close(lr);
        } else if ((rc = g_lr.dcraw_process(lr)) != LIBRAW_SUCCESS) {
            resp.status = (rc == LIBRAW_UNSUFFICIENT_MEMORY)
                ? RawHelperProto::RAW_STATUS_OOM
                : RawHelperProto::RAW_STATUS_ERROR;
            resp.librawErr = rc;
            LogPrintf("Helper ERROR: libraw_dcraw_process failed (%s) for \"%ls\"", SafeStrError(rc), displayName.c_str());
            g_lr.close(lr);
        } else {
            int memErr = 0;
            libraw_processed_image_t* img = g_lr.make_mem_image(lr, &memErr);
            if (!img || img->type != LIBRAW_IMAGE_BITMAP || img->bits != 8 ||
                (img->colors != 3 && img->colors != 1) || img->width == 0 || img->height == 0) {
                if (img) g_lr.clear_mem(img);
                resp.librawErr = (memErr != 0) ? memErr : LIBRAW_UNSUFFICIENT_MEMORY;
                resp.status = (resp.librawErr == LIBRAW_UNSUFFICIENT_MEMORY)
                    ? RawHelperProto::RAW_STATUS_OOM
                    : RawHelperProto::RAW_STATUS_ERROR;
                LogPrintf("Helper ERROR: libraw_dcraw_make_mem_image failed (%s) for \"%ls\"",
                    SafeStrError(resp.librawErr), displayName.c_str());
                g_lr.close(lr);
            } else {
                // Compute optional tone-matching LUT against the embedded JPEG BEFORE recycling datastream.
                uint8_t toneLut[256] = {};
                bool hasToneLut = false;
                if (matchCameraLook && !autoBright) {
                    if (g_lr.unpack_thumb(lr) == LIBRAW_SUCCESS) {
                        int thErr = 0;
                        libraw_processed_image_t* thumb = g_lr.make_mem_thumb(lr, &thErr);
                        if (thumb && thumb->type == LIBRAW_IMAGE_JPEG && thumb->data_size > 0) {
                            hasToneLut = ComputeMatchedToneLutFromJpeg(
                                thumb->data, thumb->data_size,
                                img->data, img->width, img->height, img->colors,
                                toneLut);
                        }
                        if (thumb) g_lr.clear_mem(thumb);
                    }
                }

                // Free LibRaw's large 16-bit scratch image before creating output shared memory.
                if (g_lr.free_image) g_lr.free_image(lr);
                if (g_lr.recycle_datastream) g_lr.recycle_datastream(lr);

                const uint32_t w = img->width;
                const uint32_t h = img->height;
                const uint64_t outBytes = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4ULL;

                wchar_t shmName[64] = {};
                MakeShmName(shmName);
                hOutShm = CreateFileMappingW(
                    INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                    static_cast<DWORD>(outBytes >> 32),
                    static_cast<DWORD>(outBytes & 0xFFFFFFFFu),
                    shmName);
                if (!hOutShm) {
                    resp.status = RawHelperProto::RAW_STATUS_OOM;
                    resp.librawErr = LIBRAW_UNSUFFICIENT_MEMORY;
                    g_lr.clear_mem(img);
                    g_lr.close(lr);
                } else {
                    auto* dstBase = static_cast<uint8_t*>(
                        MapViewOfFile(hOutShm, FILE_MAP_WRITE, 0, 0, static_cast<SIZE_T>(outBytes)));
                    if (!dstBase) {
                        CloseHandle(hOutShm);
                        hOutShm = nullptr;
                        resp.status = RawHelperProto::RAW_STATUS_OOM;
                        resp.librawErr = LIBRAW_UNSUFFICIENT_MEMORY;
                        g_lr.clear_mem(img);
                        g_lr.close(lr);
                    } else {
                        LensCorrectionOptions lensOpts;
                        lensOpts.enable = lensCorr;
                        lensOpts.enableVignetting = lensVig;
                        lensOpts.autoScale = lensAutoScale;
                        lensOpts.rawFilePath = path.empty() ? nullptr : path.c_str();
                        lensOpts.rawMemBuf = static_cast<const uint8_t*>(inShm.view);
                        lensOpts.rawMemBytes = static_cast<size_t>(req.inMemBytes);

                        const bool lensApplied = ApplyLensCorrectionToYtImage(
                            lr, img->data, w, h, img->colors, dstBase, w, lensOpts);
                        if (!lensApplied) {
                            ConvertRgbToBgrx(img->data, w, h, img->colors, dstBase);
                        }
                        if (hasToneLut) {
                            ApplyToneLutToBgrx(dstBase, w, h, w, toneLut);
                        }

                        UnmapViewOfFile(dstBase);
                        g_lr.clear_mem(img);
                        g_lr.close(lr);

                        resp.status = RawHelperProto::RAW_STATUS_OK;
                        resp.outW = static_cast<int>(w);
                        resp.outH = static_cast<int>(h);
                        resp.usedHalfSize = useHalfSize ? 1 : 0;
                        resp.dataBytes = outBytes;
                        wcsncpy_s(resp.shmName, shmName, _TRUNCATE);
                    }
                }
            }
        }

        // Release concurrency slot before waiting on client ACK so the next decode starts immediately.
        slotGuard.Release();
    } else {
        g_lr.close(lr);
        resp.status = RawHelperProto::RAW_STATUS_ERROR;
    }

    inShm.Release();

    resp.elapsedMs = static_cast<uint32_t>(GetTickCount64() - t0);
    if (req.op == RawHelperProto::RAW_OP_DECODE && resp.status == RawHelperProto::RAW_STATUS_OK) {
        LogVerbosePrintf("Helper decoded \"%ls\" -> %dx%d (half=%d arg1=%d) in %ums (make=\"%s\" model=\"%s\")",
            displayName.c_str(), resp.outW, resp.outH, resp.usedHalfSize, req.arg1,
            resp.elapsedMs, resp.make, resp.model);
    }

    const bool wrote = PipeWriteExactOv(hPipe, hIoEvent, &resp, sizeof(resp), 15000);
    if (wrote && hOutShm != nullptr) {
        uint32_t ack = 0;
        PipeReadExactOv(hPipe, hIoEvent, &ack, sizeof(ack), 30000);
    }
    if (hOutShm != nullptr) {
        CloseHandle(hOutShm);
    }

    CloseHandle(hIoEvent);
    FlushFileBuffers(hPipe);
    DisconnectNamedPipe(hPipe);
    CloseHandle(hPipe);
}

DWORD WINAPI WorkerProc(LPVOID param) {
    HANDLE hPipe = static_cast<HANDLE>(param);
    HandleClientRequest(hPipe);
    if (g_activeRequests.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        g_lastActivityTick.store(GetTickCount64(), std::memory_order_release);
        g_trimmedSinceLastReq.store(false, std::memory_order_release);
    }
    return 0;
}

DWORD WINAPI ParentWatchdogProc(LPVOID param) {
    HANDLE hParent = static_cast<HANDLE>(param);
    WaitForSingleObject(hParent, INFINITE);
    CloseHandle(hParent);
    LogVerbosePrintf("Helper parent process exited -> shutting down immediately");
    g_shutdown.store(true, std::memory_order_release);
    if (g_shutdownEvent) SetEvent(g_shutdownEvent);
    Sleep(250);
    ExitProcess(0);
}

DWORD WINAPI AcceptLoopProc(LPVOID) {
    HANDLE hConnectEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!hConnectEvent) {
        g_shutdown.store(true, std::memory_order_release);
        if (g_shutdownEvent) SetEvent(g_shutdownEvent);
        return 1;
    }

    while (!g_shutdown.load(std::memory_order_acquire)) {
        HANDLE hPipe = CreateNamedPipeW(
            g_pipeName.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES,
            65536,
            65536,
            0,
            nullptr);
        if (hPipe == INVALID_HANDLE_VALUE) {
            LogPrintf("Helper ERROR: CreateNamedPipeW failed (err=%lu)", GetLastError());
            Sleep(50);
            continue;
        }

        ResetEvent(hConnectEvent);
        OVERLAPPED ov = {};
        ov.hEvent = hConnectEvent;
        BOOL connected = ConnectNamedPipe(hPipe, &ov);
        if (!connected) {
            DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            } else if (err == ERROR_IO_PENDING) {
                HANDLE waitHandles[2] = { hConnectEvent, g_shutdownEvent };
                DWORD wr = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
                if (wr == WAIT_OBJECT_0) {
                    DWORD dummy = 0;
                    connected = GetOverlappedResult(hPipe, &ov, &dummy, FALSE);
                } else {
                    CancelIo(hPipe);
                    DWORD dummy = 0;
                    GetOverlappedResult(hPipe, &ov, &dummy, TRUE);
                    CloseHandle(hPipe);
                    break;
                }
            } else {
                CloseHandle(hPipe);
                continue;
            }
        }

        if (!connected) {
            CloseHandle(hPipe);
            continue;
        }

        g_activeRequests.fetch_add(1, std::memory_order_acq_rel);
        g_lastActivityTick.store(GetTickCount64(), std::memory_order_release);
        g_trimmedSinceLastReq.store(false, std::memory_order_release);

        if (!QueueUserWorkItem(WorkerProc, hPipe, WT_EXECUTELONGFUNCTION)) {
            g_activeRequests.fetch_sub(1, std::memory_order_acq_rel);
            DisconnectNamedPipe(hPipe);
            CloseHandle(hPipe);
        }
    }

    CloseHandle(hConnectEvent);
    return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR lpCmdLine, int) {
    HelperOptions opts = ParseOptions(lpCmdLine);
    const unsigned long sessionId = opts.parentPid != 0
        ? static_cast<unsigned long>(opts.parentPid)
        : static_cast<unsigned long>(GetCurrentProcessId());
    LogInitAppend(L"raw64", sessionId);

    if (opts.pipeName.empty()) {
        LogPrintf("Helper ERROR: --pipe argument missing");
        LogShutdown();
        return 2;
    }

    HANDLE hParent = nullptr;
    if (opts.parentPid != 0) {
        hParent = OpenProcess(SYNCHRONIZE, FALSE, opts.parentPid);
        if (!hParent) {
            LogVerbosePrintf("Helper: parent PID %lu already exited -> exiting",
                static_cast<unsigned long>(opts.parentPid));
            LogShutdown();
            return 0;
        }
    }

    if (!LoadLibRaw64()) {
        if (hParent) CloseHandle(hParent);
        LogShutdown();
        return 3;
    }

    g_pipeName = opts.pipeName;
    g_maxSlots = opts.maxConcurrent;
    g_shutdownEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    InitializeCriticalSection(&g_slotCs);
    InitializeConditionVariable(&g_slotCv);
    g_lastActivityTick.store(GetTickCount64(), std::memory_order_release);

    HANDLE hWatchdog = nullptr;
    if (hParent) {
        hWatchdog = CreateThread(nullptr, 0, ParentWatchdogProc, hParent, 0, nullptr);
        if (!hWatchdog) {
            CloseHandle(hParent);
        }
    }

    HANDLE hAccept = CreateThread(nullptr, 0, AcceptLoopProc, nullptr, 0, nullptr);
    if (!hAccept) {
        LogPrintf("Helper ERROR: CreateThread(AcceptLoopProc) failed (err=%lu)", GetLastError());
        if (hWatchdog) CloseHandle(hWatchdog);
        CloseHandle(g_shutdownEvent);
        DeleteCriticalSection(&g_slotCs);
        FreeLibrary(g_lr.hMod);
        LogShutdown();
        return 4;
    }

    LogPrintf("Helper ready: pipe=%ls parent=%lu idleExit=%us maxConcurrent=%d",
        g_pipeName.c_str(),
        static_cast<unsigned long>(opts.parentPid),
        opts.idleExitSeconds,
        g_maxSlots);

    constexpr ULONGLONG kTrimIdleMs = 5000ULL;
    const ULONGLONG idleExitMs = static_cast<ULONGLONG>(opts.idleExitSeconds) * 1000ULL;

    while (!g_shutdown.load(std::memory_order_acquire)) {
        DWORD wr = WaitForSingleObject(g_shutdownEvent, 1000);
        if (wr == WAIT_OBJECT_0) {
            break;
        }
        if (g_activeRequests.load(std::memory_order_acquire) == 0) {
            const ULONGLONG now = GetTickCount64();
            const ULONGLONG last = g_lastActivityTick.load(std::memory_order_acquire);
            const ULONGLONG idleMs = (now >= last) ? (now - last) : 0ULL;

            if (idleMs >= kTrimIdleMs && !g_trimmedSinceLastReq.load(std::memory_order_acquire)) {
                g_trimmedSinceLastReq.store(true, std::memory_order_release);
                TrimIdleMemory();
            }
            if (idleExitMs > 0 && idleMs >= idleExitMs) {
                LogVerbosePrintf("Helper idle for %llums -> exiting cleanly",
                    static_cast<unsigned long long>(idleMs));
                g_shutdown.store(true, std::memory_order_release);
                SetEvent(g_shutdownEvent);
                break;
            }
        }
    }

    WaitForSingleObject(hAccept, 2000);
    CloseHandle(hAccept);

    // Briefly allow in-flight workers to finish before teardown.
    const ULONGLONG drainStart = GetTickCount64();
    while (g_activeRequests.load(std::memory_order_acquire) > 0 &&
           (GetTickCount64() - drainStart) < 2000ULL) {
        Sleep(25);
    }

    if (hWatchdog) {
        CloseHandle(hWatchdog);
    }
    CloseHandle(g_shutdownEvent);
    DeleteCriticalSection(&g_slotCs);
    if (g_lr.hMod) {
        FreeLibrary(g_lr.hMod);
        g_lr.hMod = nullptr;
    }

    LogPrintf("Helper exiting cleanly");
    LogShutdown();
    return 0;
}
