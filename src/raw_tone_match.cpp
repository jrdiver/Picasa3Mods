#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "raw_tone_match.h"
#include "log.h"

namespace {

inline uint8_t Luma709(uint8_t r, uint8_t g, uint8_t b) {
    return static_cast<uint8_t>((54u * r + 183u * g + 19u * b + 128u) >> 8);
}

void BuildCdf(const uint32_t hist[256], double cdf[256]) {
    uint64_t total = 0;
    for (int i = 0; i < 256; ++i) total += hist[i];
    if (total == 0) {
        for (int i = 0; i < 256; ++i) cdf[i] = static_cast<double>(i) / 255.0;
        return;
    }
    uint64_t acc = 0;
    for (int i = 0; i < 256; ++i) {
        acc += hist[i];
        cdf[i] = static_cast<double>(acc) / static_cast<double>(total);
    }
}

double QuantileFromCdf(const double cdf[256], double p) {
    for (int i = 0; i < 256; ++i) {
        if (cdf[i] >= p) {
            if (i == 0 || cdf[i] <= cdf[i - 1]) {
                return static_cast<double>(i);
            }
            const double frac = (p - cdf[i - 1]) / (cdf[i] - cdf[i - 1]);
            return static_cast<double>(i - 1) + std::clamp(frac, 0.0, 1.0);
        }
    }
    return 255.0;
}

bool DecodeJpegHistogramWic(const uint8_t* jpegData, size_t jpegBytes, uint32_t outHist[256]) {
    std::memset(outHist, 0, sizeof(uint32_t) * 256);
    if (!jpegData || jpegBytes == 0 || jpegBytes > 0x7FFFFFFFu) {
        return false;
    }

    HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool needUninit = (coHr == S_OK || coHr == S_FALSE);
    if (FAILED(coHr) && coHr != RPC_E_CHANGED_MODE) {
        return false;
    }

    bool ok = false;
    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* converter = nullptr;

    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_IWICImagingFactory, reinterpret_cast<void**>(&factory));
    if (SUCCEEDED(hr) && factory) {
        hr = factory->CreateStream(&stream);
    }
    if (SUCCEEDED(hr) && stream) {
        hr = stream->InitializeFromMemory(
            const_cast<BYTE*>(static_cast<const BYTE*>(jpegData)),
            static_cast<DWORD>(jpegBytes));
    }
    if (SUCCEEDED(hr) && stream) {
        hr = factory->CreateDecoderFromStream(
            stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
    }
    if (SUCCEEDED(hr) && decoder) {
        hr = decoder->GetFrame(0, &frame);
    }

    UINT srcW = 0, srcH = 0;
    if (SUCCEEDED(hr) && frame) {
        hr = frame->GetSize(&srcW, &srcH);
    }
    if (SUCCEEDED(hr) && srcW > 0 && srcH > 0) {
        constexpr UINT kMaxDim = 160;
        UINT dstW = srcW;
        UINT dstH = srcH;
        const UINT maxSide = (srcW > srcH) ? srcW : srcH;
        if (maxSide > kMaxDim) {
            dstW = std::max(1u, static_cast<UINT>((static_cast<uint64_t>(srcW) * kMaxDim) / maxSide));
            dstH = std::max(1u, static_cast<UINT>((static_cast<uint64_t>(srcH) * kMaxDim) / maxSide));
        }

        IWICBitmapSource* source = frame;
        if (dstW != srcW || dstH != srcH) {
            hr = factory->CreateBitmapScaler(&scaler);
            if (SUCCEEDED(hr) && scaler) {
                hr = scaler->Initialize(frame, dstW, dstH, WICBitmapInterpolationModeLinear);
                if (SUCCEEDED(hr)) {
                    source = scaler;
                }
            }
        }

        if (SUCCEEDED(hr)) {
            hr = factory->CreateFormatConverter(&converter);
        }
        if (SUCCEEDED(hr) && converter) {
            hr = converter->Initialize(
                source,
                GUID_WICPixelFormat24bppRGB,
                WICBitmapDitherTypeNone,
                nullptr,
                0.0,
                WICBitmapPaletteTypeCustom);
        }
        if (SUCCEEDED(hr) && converter) {
            const UINT stride = dstW * 3;
            std::vector<uint8_t> rgb(static_cast<size_t>(stride) * dstH);
            hr = converter->CopyPixels(nullptr, stride, static_cast<UINT>(rgb.size()), rgb.data());
            if (SUCCEEDED(hr)) {
                const size_t pixels = static_cast<size_t>(dstW) * dstH;
                for (size_t i = 0; i < pixels; ++i) {
                    const uint8_t* p = rgb.data() + i * 3;
                    ++outHist[Luma709(p[0], p[1], p[2])];
                }
                ok = true;
            }
        }
    }

    if (converter) converter->Release();
    if (scaler) scaler->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (stream) stream->Release();
    if (factory) factory->Release();
    if (needUninit) CoUninitialize();
    return ok;
}

} // namespace

float ComputeCameraBaselineEv(const libraw_data_t* lr) {
    if (!lr) return 0.0f;
    float ev = 0.0f;
    const float dngBase = lr->color.dng_levels.baseline_exposure;
    if (std::isfinite(dngBase)) {
        ev += dngBase;
    }
    const float calShift = lr->makernotes.common.ExposureCalibrationShift;
    if (std::isfinite(calShift)) {
        ev += calShift;
    }
    return std::clamp(ev, -2.0f, 3.0f);
}

void ConfigureLibRawExposure(libraw_data_t* lr, bool autoBright, float userExposureEv) {
    if (!lr || autoBright) return;
    const float baseEv = ComputeCameraBaselineEv(lr);
    const float clampedUser = std::isfinite(userExposureEv) ? userExposureEv : 0.0f;
    // When LibRaw highlight recovery (>0) is active, exp_bef() runs before blend_highlights()
    // without updating pre_mul[], shifting the clip threshold and turning highlights magenta.
    // Skip automatic baseline EV in that case and let MatchCameraLook handle tone afterward.
    if (lr->params.highlight > 0 && std::fabs(clampedUser) <= 0.02f) {
        return;
    }
    const float totalEv = std::clamp(baseEv + clampedUser, -3.0f, 3.0f);
    if (std::fabs(totalEv) > 0.02f) {
        lr->params.exp_correc = 1;
        lr->params.exp_shift = std::pow(2.0f, totalEv);
        // With highlight=0 (clip), exp_preser=0 keeps neutral whites cleanly linear and clipped.
        lr->params.exp_preser = (lr->params.highlight == 0) ? 0.0f : 0.5f;
        LogVerbosePrintf("Exposure: baseEV=%.2f userEV=%.2f totalEV=%.2f shift=%.3f",
            baseEv, clampedUser, totalEv, lr->params.exp_shift);
    }
}

bool ComputeMatchedToneLutFromJpeg(
    const uint8_t* jpegData,
    size_t jpegBytes,
    const uint8_t* rawRgb,
    uint32_t rawW,
    uint32_t rawH,
    uint32_t rawChannels,
    uint8_t outLut[256]) {

    if (!outLut || !jpegData || jpegBytes == 0 || !rawRgb || rawW == 0 || rawH == 0 ||
        (rawChannels != 1 && rawChannels != 3)) {
        return false;
    }

    uint32_t jpegHist[256] = {};
    if (!DecodeJpegHistogramWic(jpegData, jpegBytes, jpegHist)) {
        return false;
    }

    uint32_t rawHist[256] = {};
    const uint32_t stepX = std::max(1u, rawW / 160u);
    const uint32_t stepY = std::max(1u, rawH / 160u);
    for (uint32_t y = 0; y < rawH; y += stepY) {
        const uint8_t* row = rawRgb + static_cast<size_t>(y) * rawW * rawChannels;
        if (rawChannels == 3) {
            for (uint32_t x = 0; x < rawW; x += stepX) {
                const uint8_t* p = row + static_cast<size_t>(x) * 3;
                ++rawHist[Luma709(p[0], p[1], p[2])];
            }
        } else {
            for (uint32_t x = 0; x < rawW; x += stepX) {
                ++rawHist[row[x]];
            }
        }
    }

    double jpegCdf[256] = {};
    double rawCdf[256] = {};
    BuildCdf(jpegHist, jpegCdf);
    BuildCdf(rawHist, rawCdf);

    struct ControlPt {
        double x;
        double y;
    };

    static const double kQuantiles[] = {
        0.01, 0.03, 0.06, 0.10, 0.15, 0.22, 0.30, 0.40, 0.50,
        0.60, 0.70, 0.78, 0.85, 0.90, 0.94, 0.97, 0.99
    };

    std::vector<ControlPt> pts;
    pts.reserve(std::size(kQuantiles) + 2);
    pts.push_back({ 0.0, 0.0 });

    double dbgX50 = 128.0, dbgY50 = 128.0, dbgX90 = 230.0, dbgY90 = 230.0;
    for (double q : kQuantiles) {
        const double rx = QuantileFromCdf(rawCdf, q);
        double jy = QuantileFromCdf(jpegCdf, q);

        // Clamp tone lift/darkening to avoid blowing up dark night-sky noise floors or clipping highlights.
        const double maxY = std::min(255.0, rx * 2.4 + 10.0);
        const double minY = std::max(0.0, rx * 0.40 - 6.0);
        jy = std::clamp(jy, minY, maxY);

        if (std::fabs(q - 0.50) < 1e-6) {
            dbgX50 = rx;
            dbgY50 = jy;
        } else if (std::fabs(q - 0.90) < 1e-6) {
            dbgX90 = rx;
            dbgY90 = jy;
        }

        if (rx <= pts.back().x + 0.5) {
            // Merge near-duplicate x values, keeping monotonic non-decreasing y.
            pts.back().y = std::max(pts.back().y, jy);
            continue;
        }
        if (jy < pts.back().y) {
            jy = pts.back().y;
        }
        pts.push_back({ rx, jy });
    }

    if (pts.back().x < 254.5) {
        pts.push_back({ 255.0, 255.0 });
    } else {
        pts.back().x = 255.0;
        pts.back().y = 255.0;
    }

    // Piecewise-linear interpolation to 256-entry curve.
    double curve[256] = {};
    size_t seg = 0;
    for (int i = 0; i < 256; ++i) {
        const double x = static_cast<double>(i);
        while (seg + 1 < pts.size() && pts[seg + 1].x < x) {
            ++seg;
        }
        if (seg + 1 >= pts.size()) {
            curve[i] = pts.back().y;
        } else {
            const double x0 = pts[seg].x;
            const double x1 = pts[seg + 1].x;
            const double t = (x1 > x0) ? std::clamp((x - x0) / (x1 - x0), 0.0, 1.0) : 0.0;
            curve[i] = pts[seg].y + (pts[seg + 1].y - pts[seg].y) * t;
        }
    }

    // Smooth with 3 passes of [1, 2, 4, 2, 1] / 10 keeping endpoints anchored.
    double tmp[256] = {};
    for (int pass = 0; pass < 3; ++pass) {
        tmp[0] = 0.0;
        tmp[255] = 255.0;
        for (int i = 1; i < 255; ++i) {
            const int im2 = std::max(0, i - 2);
            const int im1 = std::max(0, i - 1);
            const int ip1 = std::min(255, i + 1);
            const int ip2 = std::min(255, i + 2);
            tmp[i] = (curve[im2] + 2.0 * curve[im1] + 4.0 * curve[i] +
                      2.0 * curve[ip1] + curve[ip2]) / 10.0;
        }
        std::memcpy(curve, tmp, sizeof(curve));
    }

    // Enforce monotonic [0..255] output with max slope <= 3 per step to prevent posterization.
    outLut[0] = 0;
    int prev = 0;
    for (int i = 1; i < 255; ++i) {
        int v = static_cast<int>(curve[i] + 0.5);
        v = std::clamp(v, prev, std::min(255, prev + 3));
        outLut[i] = static_cast<uint8_t>(v);
        prev = v;
    }
    outLut[255] = 255;

    LogVerbosePrintf("ToneMatch: x50=%.0f->%.0f, x90=%.0f->%.0f (lut[128]=%u)",
        dbgX50, dbgY50, dbgX90, dbgY90, static_cast<unsigned>(outLut[128]));
    return true;
}

void ApplyToneLutToBgrx(
    uint8_t* bgrx,
    uint32_t width,
    uint32_t height,
    uint32_t stridePixels,
    const uint8_t lut[256]) {
    if (!bgrx || !lut || width == 0 || height == 0 || stridePixels < width) {
        return;
    }
    // Luminance-preserving highlight-safe tone scaling prevents per-channel clipping
    // from shifting near-white pixels into pink/magenta/yellow casts.
    float scaleLut[256] = {};
    for (int i = 1; i < 256; ++i) {
        scaleLut[i] = static_cast<float>(lut[i]) / static_cast<float>(i);
    }
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t* row = bgrx + static_cast<size_t>(y) * stridePixels * 4;
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t b = row[0];
            const uint8_t g = row[1];
            const uint8_t r = row[2];
            const uint8_t yIn = Luma709(r, g, b);
            if (yIn == 0) {
                const uint8_t z = lut[0];
                row[0] = z;
                row[1] = z;
                row[2] = z;
            } else {
                const float yt = static_cast<float>(lut[yIn]);
                const float s = scaleLut[yIn];
                float rf = static_cast<float>(r) * s;
                float gf = static_cast<float>(g) * s;
                float bf = static_cast<float>(b) * s;
                const float mx = std::max(rf, std::max(gf, bf));
                if (mx > 255.0f) {
                    if (yt >= 255.0f || mx <= yt + 1e-4f) {
                        rf = gf = bf = 255.0f;
                    } else {
                        const float t = std::clamp((255.0f - yt) / (mx - yt), 0.0f, 1.0f);
                        rf = yt + t * (rf - yt);
                        gf = yt + t * (gf - yt);
                        bf = yt + t * (bf - yt);
                    }
                }
                row[0] = static_cast<uint8_t>(std::clamp(static_cast<int>(bf + 0.5f), 0, 255));
                row[1] = static_cast<uint8_t>(std::clamp(static_cast<int>(gf + 0.5f), 0, 255));
                row[2] = static_cast<uint8_t>(std::clamp(static_cast<int>(rf + 0.5f), 0, 255));
            }
            row += 4;
        }
    }
}
