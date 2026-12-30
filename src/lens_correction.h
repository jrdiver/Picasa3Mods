#pragma once

#include <cstdint>

#ifndef LIBRAW_NODLL
#define LIBRAW_NODLL
#endif
#include "libraw/libraw.h"

struct LensCorrectionOptions {
    bool enable = true;
    bool enableVignetting = true;
    bool autoScale = true;
    const wchar_t* rawFilePath = nullptr;
    const uint8_t* rawMemBuf = nullptr;
    size_t rawMemBytes = 0;
};

// Returns true if a lens correction (DNG OpcodeList3 or Lensfun XML profile) was found and
// rendered directly from srcRgb into dstBgrx. Returns false if no correction applies.
bool ApplyLensCorrectionToYtImage(
    const libraw_data_t* lr,
    const uint8_t* srcRgb,
    uint32_t width,
    uint32_t height,
    uint32_t srcChannels,
    uint8_t* dstBgrx,
    uint32_t dstStridePixels,
    const LensCorrectionOptions& opts);
