#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdint>

namespace RawHelperProto {

constexpr uint32_t kMagic    = 0x50524831u; // 'PRH1'
constexpr uint32_t kVersion  = 2u;
constexpr uint32_t kAckMagic = 0x41434B31u; // 'ACK1'
constexpr uint32_t kMaxPathChars = 32768u;

enum Op : uint32_t {
    RAW_OP_PING     = 1,
    RAW_OP_IDENTIFY = 2,
    RAW_OP_THUMB    = 3,
    RAW_OP_DECODE   = 4,
    RAW_OP_SHUTDOWN = 5
};

enum Status : int32_t {
    RAW_STATUS_OK          = 0,
    RAW_STATUS_UNSUPPORTED = 1,
    RAW_STATUS_ERROR       = -1,
    RAW_STATUS_OOM         = -2
};

enum Flags : uint32_t {
    RAW_FLAG_USE_CAMERA_WB    = 1u << 0,
    RAW_FLAG_AUTO_BRIGHT      = 1u << 1,
    RAW_FLAG_HALF_SIZE        = 1u << 2,
    RAW_FLAG_PREVIEW_HALF     = 1u << 3,
    RAW_FLAG_FORCE_HALF_SIZE  = 1u << 4,
    RAW_FLAG_LENS_CORRECTION  = 1u << 5,
    RAW_FLAG_LENS_VIGNETTING   = 1u << 6,
    RAW_FLAG_LENS_AUTO_SCALE   = 1u << 7,
    RAW_FLAG_MATCH_CAMERA_LOOK = 1u << 8
};

#pragma pack(push, 4)
struct RawHelperRequest {
    uint32_t magic;
    uint32_t version;
    uint32_t op;
    uint32_t flags;
    int32_t  highlightMode;
    int32_t  fbddNoiseReduction;
    int32_t  demosaicQuality;
    int32_t  arg1;
    float    waveletDenoise;
    float    exposureEV;     // User exposure bias in EV (added to camera baseline EV)
    uint32_t pathChars;      // UTF-16 code units immediately following header (excluding NUL)
    uint64_t inMemBytes;     // Non-zero when input RAW bytes are provided via inShmName
    wchar_t  inShmName[64];  // NUL-terminated mapping name for in-memory RAW input
};

struct RawHelperResponse {
    uint32_t magic;
    uint32_t version;
    int32_t  status;
    int32_t  librawErr;
    int32_t  origW;
    int32_t  origH;
    int32_t  outW;
    int32_t  outH;
    int32_t  flip;
    int32_t  usedHalfSize;
    uint64_t dataBytes;
    uint32_t helperPid;
    uint32_t elapsedMs;
    wchar_t  shmName[64];    // NUL-terminated mapping name for decoded BGRX or JPEG thumb
    char     make[64];
    char     model[64];
};
#pragma pack(pop)

static_assert(sizeof(wchar_t) == 2, "Expected 16-bit wchar_t on Windows");
static_assert(sizeof(RawHelperRequest) == 180, "RawHelperRequest layout mismatch");
static_assert(sizeof(RawHelperResponse) == 312, "RawHelperResponse layout mismatch");

inline bool PipeReadExact(HANDLE hPipe, void* buffer, DWORD byteCount) {
    auto* dst = static_cast<uint8_t*>(buffer);
    DWORD total = 0;
    while (total < byteCount) {
        DWORD got = 0;
        if (!ReadFile(hPipe, dst + total, byteCount - total, &got, nullptr) || got == 0) {
            return false;
        }
        total += got;
    }
    return true;
}

inline bool PipeWriteExact(HANDLE hPipe, const void* buffer, DWORD byteCount) {
    const auto* src = static_cast<const uint8_t*>(buffer);
    DWORD total = 0;
    while (total < byteCount) {
        DWORD sent = 0;
        if (!WriteFile(hPipe, src + total, byteCount - total, &sent, nullptr) || sent == 0) {
            return false;
        }
        total += sent;
    }
    return true;
}

} // namespace RawHelperProto
