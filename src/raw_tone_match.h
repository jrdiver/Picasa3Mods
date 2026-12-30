#pragma once

#include <cstddef>
#include <cstdint>

#ifndef LIBRAW_NODLL
#define LIBRAW_NODLL
#endif
#include "libraw/libraw.h"

// Reads DNG BaselineExposure and maker-note ExposureCalibrationShift (in EV), clamped to [-2.0, +3.0].
float ComputeCameraBaselineEv(const libraw_data_t* lr);

// Applies camera baseline EV + user ExposureEV using LibRaw's highlight-preserving 16-bit exposure shift
// when autoBright is disabled.
void ConfigureLibRawExposure(libraw_data_t* lr, bool autoBright, float userExposureEv);

// Matches the luminance distribution of the decoded RAW RGB buffer to the embedded camera JPEG
// preview (decoded at <= 160x160 via WIC) and outputs a smooth, clamped, monotonic 256-entry LUT.
bool ComputeMatchedToneLutFromJpeg(
    const uint8_t* jpegData,
    size_t jpegBytes,
    const uint8_t* rawRgb,
    uint32_t rawW,
    uint32_t rawH,
    uint32_t rawChannels,
    uint8_t outLut[256]);

// Applies a 256-entry tone LUT to B, G, R channels in a top-down 32-bit BGRX image buffer.
void ApplyToneLutToBgrx(
    uint8_t* bgrx,
    uint32_t width,
    uint32_t height,
    uint32_t stridePixels,
    const uint8_t lut[256]);
