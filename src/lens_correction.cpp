#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "lens_correction.h"
#include "log.h"

namespace {
    // --- sRGB <-> Linear LUTs for photometrically accurate vignetting ---
    INIT_ONCE g_lutOnce = INIT_ONCE_STATIC_INIT;
    float g_srgbToLin[256] = {};
    uint8_t g_linToSrgb[4096] = {};

    BOOL CALLBACK InitSrgbLuts(PINIT_ONCE, PVOID, PVOID*) {
        for (int i = 0; i < 256; ++i) {
            double c = static_cast<double>(i) / 255.0;
            double lin = (c <= 0.04045) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
            g_srgbToLin[i] = static_cast<float>(lin);
        }
        for (int i = 0; i < 4096; ++i) {
            double lin = static_cast<double>(i) / 4095.0;
            double srgb = (lin <= 0.0031308) ? (lin * 12.92) : (1.055 * std::pow(lin, 1.0 / 2.4) - 0.055);
            int v = static_cast<int>(srgb * 255.0 + 0.5);
            g_linToSrgb[i] = static_cast<uint8_t>(std::clamp(v, 0, 255));
        }
        return TRUE;
    }

    inline void ApplyVignetteGainRgb(uint8_t& rVal, uint8_t& gVal, uint8_t& bVal, float gain) {
        float rL = g_srgbToLin[rVal] * gain;
        float gL = g_srgbToLin[gVal] * gain;
        float bL = g_srgbToLin[bVal] * gain;
        const float mx = std::max(rL, std::max(gL, bL));
        if (mx > 1.0f) {
            const float yL = 0.2126f * rL + 0.7152f * gL + 0.0722f * bL;
            if (yL >= 1.0f || mx <= yL + 1e-5f) {
                rL = gL = bL = 1.0f;
            } else {
                const float t = std::clamp((1.0f - yL) / (mx - yL), 0.0f, 1.0f);
                rL = yL + t * (rL - yL);
                gL = yL + t * (gL - yL);
                bL = yL + t * (bL - yL);
            }
        }
        auto toSrgb = [](float lin) -> uint8_t {
            if (lin <= 0.0f) return 0;
            if (lin >= 1.0f) return 255;
            int idx = static_cast<int>(lin * 4095.0f + 0.5f);
            if (idx > 4095) idx = 4095;
            return g_linToSrgb[idx];
        };
        rVal = toSrgb(rL);
        gVal = toSrgb(gL);
        bVal = toSrgb(bL);
    }

    // --- DNG OpcodeList3 structures ---
    struct DngWarpPlane {
        double kr[4] = { 1.0, 0.0, 0.0, 0.0 };
        double kt[2] = { 0.0, 0.0 };
    };

    struct DngWarpOp {
        bool active = false;
        bool isFisheye = false;
        uint32_t numPlanes = 0;
        DngWarpPlane planes[3];
        double cx = 0.5;
        double cy = 0.5;
    };

    struct DngVigOp {
        bool active = false;
        double k[5] = {};
        double cx = 0.5;
        double cy = 0.5;
    };

    struct DngCorrection {
        bool hasAny = false;
        DngWarpOp warp;
        DngVigOp vig;
    };

    bool ReadBeU32(const uint8_t* data, size_t len, size_t& pos, uint32_t& out) {
        if (pos + 4 > len) return false;
        uint32_t raw = 0;
        std::memcpy(&raw, data + pos, 4);
        out = _byteswap_ulong(raw);
        pos += 4;
        return true;
    }

    bool ReadBeF64(const uint8_t* data, size_t len, size_t& pos, double& out) {
        if (pos + 8 > len) return false;
        uint64_t raw = 0;
        std::memcpy(&raw, data + pos, 8);
        uint64_t swapped = _byteswap_uint64(raw);
        std::memcpy(&out, &swapped, 8);
        pos += 8;
        return true;
    }

    DngCorrection ParseDngOpcodeList3(const libraw_data_t* lr) {
        DngCorrection out;
        if (!lr) return out;
        const auto& op = lr->color.dng_levels.rawopcodes[2]; // OpcodeList3
        if (!op.data || op.len < 4) return out;

        const auto* data = static_cast<const uint8_t*>(op.data);
        const size_t len = op.len;
        size_t pos = 0;
        uint32_t count = 0;
        if (!ReadBeU32(data, len, pos, count) || count == 0 || count > 256) return out;

        for (uint32_t i = 0; i < count; ++i) {
            uint32_t id = 0, ver = 0, flags = 0, paramSize = 0;
            if (!ReadBeU32(data, len, pos, id) ||
                !ReadBeU32(data, len, pos, ver) ||
                !ReadBeU32(data, len, pos, flags) ||
                !ReadBeU32(data, len, pos, paramSize)) {
                break;
            }
            if (pos + paramSize > len) break;
            size_t pPos = pos;
            const size_t pEnd = pos + paramSize;
            pos = pEnd;

            if (id == 1 && !out.warp.active) { // WarpRectilinear
                uint32_t numPlanes = 0;
                if (!ReadBeU32(data, pEnd, pPos, numPlanes)) continue;
                if (numPlanes != 1 && numPlanes != 3) continue;
                if (pPos + static_cast<size_t>(numPlanes) * 48 + 16 > pEnd) continue;
                DngWarpOp w;
                w.isFisheye = false;
                w.numPlanes = numPlanes;
                bool ok = true;
                for (uint32_t p = 0; p < numPlanes && ok; ++p) {
                    ok &= ReadBeF64(data, pEnd, pPos, w.planes[p].kr[0]);
                    ok &= ReadBeF64(data, pEnd, pPos, w.planes[p].kr[1]);
                    ok &= ReadBeF64(data, pEnd, pPos, w.planes[p].kr[2]);
                    ok &= ReadBeF64(data, pEnd, pPos, w.planes[p].kr[3]);
                    ok &= ReadBeF64(data, pEnd, pPos, w.planes[p].kt[0]);
                    ok &= ReadBeF64(data, pEnd, pPos, w.planes[p].kt[1]);
                }
                ok &= ReadBeF64(data, pEnd, pPos, w.cx);
                ok &= ReadBeF64(data, pEnd, pPos, w.cy);
                if (ok) {
                    w.active = true;
                    out.warp = w;
                    out.hasAny = true;
                }
            } else if (id == 2 && !out.warp.active) { // WarpFisheye
                uint32_t numPlanes = 0;
                if (!ReadBeU32(data, pEnd, pPos, numPlanes)) continue;
                if (numPlanes != 1 && numPlanes != 3) continue;
                if (pPos + static_cast<size_t>(numPlanes) * 32 + 16 > pEnd) continue;
                DngWarpOp w;
                w.isFisheye = true;
                w.numPlanes = numPlanes;
                bool ok = true;
                for (uint32_t p = 0; p < numPlanes && ok; ++p) {
                    ok &= ReadBeF64(data, pEnd, pPos, w.planes[p].kr[0]);
                    ok &= ReadBeF64(data, pEnd, pPos, w.planes[p].kr[1]);
                    ok &= ReadBeF64(data, pEnd, pPos, w.planes[p].kr[2]);
                    ok &= ReadBeF64(data, pEnd, pPos, w.planes[p].kr[3]);
                }
                ok &= ReadBeF64(data, pEnd, pPos, w.cx);
                ok &= ReadBeF64(data, pEnd, pPos, w.cy);
                if (ok) {
                    w.active = true;
                    out.warp = w;
                    out.hasAny = true;
                }
            } else if (id == 3 && !out.vig.active) { // FixVignetteRadial
                if (pPos + 56 > pEnd) continue;
                DngVigOp v;
                bool ok = true;
                for (int k = 0; k < 5; ++k) {
                    ok &= ReadBeF64(data, pEnd, pPos, v.k[k]);
                }
                ok &= ReadBeF64(data, pEnd, pPos, v.cx);
                ok &= ReadBeF64(data, pEnd, pPos, v.cy);
                if (ok) {
                    v.active = true;
                    out.vig = v;
                    out.hasAny = true;
                }
            }
        }
        return out;
    }

    // --- Sony ARW embedded lens correction (tags 0x7032 / 0x7035 / 0x7037) ---
    struct SonyArwCorrection {
        bool hasAny = false;
        bool hasVig = false;
        bool hasCa = false;
        bool hasDist = false;
        int vigCount = 0;
        int16_t vigKnots[16] = {};
        int caCount = 0;
        int16_t caRedKnots[16] = {};
        int16_t caBlueKnots[16] = {};
        int distCount = 0;
        int16_t distKnots[16] = {};
    };

    struct TiffSource {
        const uint8_t* mem = nullptr;
        size_t memSize = 0;
        HANDLE hFile = INVALID_HANDLE_VALUE;
        uint64_t fileSize = 0;
        bool bigEndian = false;

        TiffSource(const uint8_t* buf, size_t bytes, const wchar_t* path) {
            if (buf && bytes > 0) {
                mem = buf;
                memSize = bytes;
                fileSize = bytes;
            } else if (path && path[0] != L'\0') {
                hFile = CreateFileW(
                    path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (hFile != INVALID_HANDLE_VALUE) {
                    LARGE_INTEGER li = {};
                    if (GetFileSizeEx(hFile, &li) && li.QuadPart > 0) {
                        fileSize = static_cast<uint64_t>(li.QuadPart);
                    } else {
                        CloseHandle(hFile);
                        hFile = INVALID_HANDLE_VALUE;
                    }
                }
            }
        }

        ~TiffSource() {
            if (hFile != INVALID_HANDLE_VALUE) {
                CloseHandle(hFile);
                hFile = INVALID_HANDLE_VALUE;
            }
        }

        TiffSource(const TiffSource&) = delete;
        TiffSource& operator=(const TiffSource&) = delete;

        bool IsOpen() const {
            return (mem != nullptr && memSize >= 8) || (hFile != INVALID_HANDLE_VALUE && fileSize >= 8);
        }

        bool ReadBytes(uint64_t offset, void* outBuf, size_t len) const {
            if (len == 0) return true;
            if (offset > fileSize || len > fileSize - offset) return false;
            if (mem) {
                std::memcpy(outBuf, mem + static_cast<size_t>(offset), len);
                return true;
            }
            if (hFile == INVALID_HANDLE_VALUE || len > 0x7FFFFFFFu) return false;
            LARGE_INTEGER li = {};
            li.QuadPart = static_cast<LONGLONG>(offset);
            if (!SetFilePointerEx(hFile, li, nullptr, FILE_BEGIN)) return false;
            DWORD got = 0;
            if (!ReadFile(hFile, outBuf, static_cast<DWORD>(len), &got, nullptr)) return false;
            return got == static_cast<DWORD>(len);
        }

        uint16_t DecodeU16(const uint8_t* p) const {
            return bigEndian
                ? static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1])
                : static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
        }

        uint32_t DecodeU32(const uint8_t* p) const {
            return bigEndian
                ? ((static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                   (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]))
                : (static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
                   (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24));
        }

        bool ReadI16Array(uint64_t offset, uint32_t count, int16_t* outVals, uint32_t maxCount) const {
            if (count == 0 || count > maxCount) return false;
            uint8_t buf[68] = {};
            const size_t bytes = static_cast<size_t>(count) * 2;
            if (bytes > sizeof(buf)) return false;
            if (!ReadBytes(offset, buf, bytes)) return false;
            for (uint32_t i = 0; i < count; ++i) {
                outVals[i] = static_cast<int16_t>(DecodeU16(buf + i * 2));
            }
            return true;
        }
    };

    bool ContainsCaseInsensitive(const char* haystack, const char* needle) {
        if (!haystack || !needle || !needle[0]) return false;
        const size_t nLen = std::strlen(needle);
        for (const char* p = haystack; *p != '\0'; ++p) {
            bool match = true;
            for (size_t i = 0; i < nLen; ++i) {
                if (p[i] == '\0' ||
                    std::tolower(static_cast<unsigned char>(p[i])) !=
                    std::tolower(static_cast<unsigned char>(needle[i]))) {
                    match = false;
                    break;
                }
            }
            if (match) return true;
        }
        return false;
    }

    SonyArwCorrection ParseSonyArwCorrection(const libraw_data_t* lr, const LensCorrectionOptions& opts) {
        SonyArwCorrection out;
        if (!lr || !ContainsCaseInsensitive(lr->idata.make, "sony")) {
            return out;
        }
        if ((!opts.rawMemBuf || opts.rawMemBytes < 8) && (!opts.rawFilePath || opts.rawFilePath[0] == L'\0')) {
            return out;
        }

        TiffSource src(opts.rawMemBuf, opts.rawMemBytes, opts.rawFilePath);
        if (!src.IsOpen()) return out;

        uint8_t hdr[8] = {};
        if (!src.ReadBytes(0, hdr, 8)) return out;
        if (hdr[0] == 'I' && hdr[1] == 'I') {
            src.bigEndian = false;
        } else if (hdr[0] == 'M' && hdr[1] == 'M') {
            src.bigEndian = true;
        } else {
            return out;
        }
        if (src.DecodeU16(hdr + 2) != 42) return out;

        const uint32_t ifd0 = src.DecodeU32(hdr + 4);
        if (ifd0 < 8 || ifd0 >= src.fileSize) return out;

        std::vector<uint64_t> queue;
        std::vector<uint64_t> visited;
        queue.reserve(16);
        visited.reserve(16);

        auto enqueueIfd = [&](uint64_t off) {
            if (off < 8 || off + 2 > src.fileSize || visited.size() >= 12) return;
            for (uint64_t v : visited) {
                if (v == off) return;
            }
            visited.push_back(off);
            queue.push_back(off);
        };

        enqueueIfd(ifd0);

        size_t qIdx = 0;
        while (qIdx < queue.size()) {
            const uint64_t ifdOff = queue[qIdx++];
            uint8_t countBuf[2] = {};
            if (!src.ReadBytes(ifdOff, countBuf, 2)) continue;
            const uint16_t entryCount = src.DecodeU16(countBuf);
            if (entryCount == 0 || entryCount > 512) continue;

            const size_t tableBytes = static_cast<size_t>(entryCount) * 12;
            std::vector<uint8_t> table(tableBytes);
            if (!src.ReadBytes(ifdOff + 2, table.data(), tableBytes)) continue;

            for (uint16_t i = 0; i < entryCount; ++i) {
                const uint8_t* ent = table.data() + static_cast<size_t>(i) * 12;
                const uint16_t tag = src.DecodeU16(ent);
                const uint16_t type = src.DecodeU16(ent + 2);
                const uint32_t count = src.DecodeU32(ent + 4);
                const uint32_t valOff = src.DecodeU32(ent + 8);

                if (tag == 0x8769 && count == 1 && (type == 4 || type == 13)) {
                    enqueueIfd(valOff);
                } else if (tag == 0x014A && (type == 4 || type == 13) && count >= 1 && count <= 16) {
                    if (count == 1) {
                        enqueueIfd(valOff);
                    } else {
                        uint8_t subBuf[64] = {};
                        const size_t subBytes = static_cast<size_t>(count) * 4;
                        if (src.ReadBytes(valOff, subBuf, subBytes)) {
                            for (uint32_t s = 0; s < count; ++s) {
                                enqueueIfd(src.DecodeU32(subBuf + s * 4));
                            }
                        }
                    }
                } else if (tag == 0x7032 && !out.hasVig && (type == 8 || type == 3) && count >= 3 && count <= 17) {
                    int16_t vals[17] = {};
                    if (src.ReadI16Array(valOff, count, vals, 17)) {
                        const int n = vals[0];
                        if (n >= 2 && n <= 16 && static_cast<uint32_t>(n) <= count - 1) {
                            bool anyNonZero = false;
                            for (int k = 0; k < n; ++k) {
                                out.vigKnots[k] = vals[k + 1];
                                if (vals[k + 1] != 0) anyNonZero = true;
                            }
                            if (anyNonZero) {
                                out.vigCount = n;
                                out.hasVig = true;
                                out.hasAny = true;
                            }
                        }
                    }
                } else if (tag == 0x7035 && !out.hasCa && (type == 8 || type == 3) && count >= 5 && count <= 33) {
                    int16_t vals[33] = {};
                    if (src.ReadI16Array(valOff, count, vals, 33)) {
                        const int total = vals[0];
                        if (total >= 4 && total <= 32 && (total % 2) == 0 && static_cast<uint32_t>(total) <= count - 1) {
                            const int n = total / 2;
                            bool anyNonZero = false;
                            for (int k = 0; k < n; ++k) {
                                out.caRedKnots[k] = vals[1 + k];
                                out.caBlueKnots[k] = vals[1 + n + k];
                                if (out.caRedKnots[k] != 0 || out.caBlueKnots[k] != 0) anyNonZero = true;
                            }
                            if (anyNonZero) {
                                out.caCount = n;
                                out.hasCa = true;
                                out.hasAny = true;
                            }
                        }
                    }
                } else if (tag == 0x7037 && !out.hasDist && (type == 8 || type == 3) && count >= 3 && count <= 17) {
                    int16_t vals[17] = {};
                    if (src.ReadI16Array(valOff, count, vals, 17)) {
                        const int n = vals[0];
                        if (n >= 2 && n <= 16 && static_cast<uint32_t>(n) <= count - 1) {
                            bool anyNonZero = false;
                            for (int k = 0; k < n; ++k) {
                                out.distKnots[k] = vals[k + 1];
                                if (vals[k + 1] != 0) anyNonZero = true;
                            }
                            if (anyNonZero) {
                                out.distCount = n;
                                out.hasDist = true;
                                out.hasAny = true;
                            }
                        }
                    }
                }
            }

            uint8_t nextBuf[4] = {};
            if (src.ReadBytes(ifdOff + 2 + tableBytes, nextBuf, 4)) {
                const uint32_t nextOff = src.DecodeU32(nextBuf);
                if (nextOff != 0) enqueueIfd(nextOff);
            }
        }
        return out;
    }

    inline double EvalSonyKnots(const int16_t* knots, int n, double rho) {
        if (!knots || n <= 0) return 0.0;
        if (n == 1) return static_cast<double>(knots[0]);
        const double r = std::clamp(rho, 0.0, 1.0);
        const double pos = r * static_cast<double>(n - 1);
        int i0 = static_cast<int>(pos);
        if (i0 >= n - 1) return static_cast<double>(knots[n - 1]);
        const double t = pos - static_cast<double>(i0);
        return static_cast<double>(knots[i0]) + (static_cast<double>(knots[i0 + 1]) - static_cast<double>(knots[i0])) * t;
    }

    // --- Lensfun XML profile structures & zero-dependency parser ---
    enum class LfDistModel { None, PtLens, Poly3, Poly5 };
    enum class LfTcaModel  { None, Linear, Poly3 };

    struct LfDistEntry {
        LfDistModel model = LfDistModel::None;
        double focal = 0.0;
        double a = 0.0, b = 0.0, c = 0.0;
        double k1 = 0.0, k2 = 0.0;
    };

    struct LfTcaEntry {
        LfTcaModel model = LfTcaModel::None;
        double focal = 0.0;
        double kr = 1.0, kb = 1.0;
        double vr = 1.0, vb = 1.0;
        double cr = 0.0, cb = 0.0;
        double br = 0.0, bb = 0.0;
    };

    struct LfVigEntry {
        double focal = 0.0;
        double aperture = 0.0;
        double distance = 1000.0;
        double k1 = 0.0, k2 = 0.0, k3 = 0.0;
    };

    struct LfLensProfile {
        std::string maker;
        std::string model;
        std::string normModel;
        std::vector<std::string> modelTokens;
        double cropFactor = 1.0;
        std::vector<LfDistEntry> dist;
        std::vector<LfTcaEntry> tca;
        std::vector<LfVigEntry> vig;
    };

    INIT_ONCE g_lfOnce = INIT_ONCE_STATIC_INIT;
    std::vector<LfLensProfile> g_lfProfiles;

    std::wstring GetExeDirW() {
        wchar_t buf[MAX_PATH] = {};
        DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
        if (len == 0 || len >= MAX_PATH) return L"";
        std::wstring p(buf, len);
        size_t pos = p.find_last_of(L"\\/");
        return (pos == std::wstring::npos) ? L"" : p.substr(0, pos);
    }

    std::string ToLowerTrim(const std::string& s) {
        size_t start = 0;
        while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
        size_t end = s.size();
        while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
        std::string out;
        out.reserve(end - start);
        for (size_t i = start; i < end; ++i) {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(s[i]))));
        }
        return out;
    }

    std::string NormalizeAlnum(const std::string& s) {
        std::string out;
        out.reserve(s.size() + 8);
        bool prevSpace = true;
        int prevKind = 0; // 0=none, 1=alpha, 2=digit
        for (unsigned char ch : s) {
            if (std::isalnum(ch)) {
                const int kind = std::isdigit(ch) ? 2 : 1;
                if (!prevSpace && prevKind != 0 && prevKind != kind) {
                    out.push_back(' ');
                }
                out.push_back(static_cast<char>(std::tolower(ch)));
                prevSpace = false;
                prevKind = kind;
            } else if (!prevSpace) {
                out.push_back(' ');
                prevSpace = true;
                prevKind = 0;
            }
        }
        if (!out.empty() && out.back() == ' ') out.pop_back();
        return out;
    }

    std::vector<std::string> SplitTokens(const std::string& norm) {
        std::vector<std::string> toks;
        size_t i = 0;
        while (i < norm.size()) {
            while (i < norm.size() && norm[i] == ' ') ++i;
            size_t j = i;
            while (j < norm.size() && norm[j] != ' ') ++j;
            if (j > i) toks.push_back(norm.substr(i, j - i));
            i = j;
        }
        return toks;
    }

    std::string ExtractTagText(const std::string& block, const char* openTag, const char* closeTag) {
        size_t s = block.find(openTag);
        if (s == std::string::npos) return "";
        size_t gt = block.find('>', s);
        if (gt == std::string::npos) return "";
        size_t e = block.find(closeTag, gt + 1);
        if (e == std::string::npos) return "";
        return block.substr(gt + 1, e - (gt + 1));
    }

    bool ExtractAttr(const std::string& tag, const char* attrName, std::string& outVal) {
        std::string needle = std::string(attrName) + "=";
        size_t pos = 0;
        while ((pos = tag.find(needle, pos)) != std::string::npos) {
            if (pos > 0 && (std::isalnum(static_cast<unsigned char>(tag[pos - 1])) || tag[pos - 1] == '_' || tag[pos - 1] == '-')) {
                pos += needle.size();
                continue;
            }
            size_t vStart = pos + needle.size();
            if (vStart >= tag.size()) return false;
            char q = tag[vStart];
            if (q != '"' && q != '\'') {
                pos += needle.size();
                continue;
            }
            size_t vEnd = tag.find(q, vStart + 1);
            if (vEnd == std::string::npos) return false;
            outVal = tag.substr(vStart + 1, vEnd - (vStart + 1));
            return true;
        }
        return false;
    }

    double ExtractAttrDouble(const std::string& tag, const char* attrName, double defVal) {
        std::string val;
        if (!ExtractAttr(tag, attrName, val)) return defVal;
        return std::strtod(val.c_str(), nullptr);
    }

    void ParseLensfunFile(const std::wstring& path, std::vector<LfLensProfile>& outProfiles) {
        std::ifstream ifs(path, std::ios::binary);
        if (!ifs) return;
        std::ostringstream oss;
        oss << ifs.rdbuf();
        std::string xml = oss.str();

        size_t pos = 0;
        while ((pos = xml.find("<lens>", pos)) != std::string::npos) {
            size_t end = xml.find("</lens>", pos + 6);
            if (end == std::string::npos) break;
            std::string block = xml.substr(pos + 6, end - (pos + 6));
            pos = end + 7;

            LfLensProfile prof;
            prof.maker = ToLowerTrim(ExtractTagText(block, "<maker", "</maker>"));
            prof.model = ExtractTagText(block, "<model", "</model>");
            if (prof.model.empty()) continue;
            prof.normModel = NormalizeAlnum(prof.model);
            prof.modelTokens = SplitTokens(prof.normModel);
            std::string cropStr = ExtractTagText(block, "<cropfactor", "</cropfactor>");
            if (!cropStr.empty()) {
                prof.cropFactor = std::strtod(cropStr.c_str(), nullptr);
            }

            size_t cStart = block.find("<calibration>");
            size_t cEnd = (cStart != std::string::npos) ? block.find("</calibration>", cStart) : std::string::npos;
            if (cStart == std::string::npos || cEnd == std::string::npos) continue;
            std::string cal = block.substr(cStart, cEnd - cStart);

            // Parse <distortion .../>
            size_t tp = 0;
            while ((tp = cal.find("<distortion", tp)) != std::string::npos) {
                size_t te = cal.find('>', tp);
                if (te == std::string::npos) break;
                std::string tag = cal.substr(tp, te - tp + 1);
                tp = te + 1;
                std::string modelStr;
                if (!ExtractAttr(tag, "model", modelStr)) continue;
                LfDistEntry e;
                e.focal = ExtractAttrDouble(tag, "focal", 0.0);
                if (modelStr == "ptlens") {
                    e.model = LfDistModel::PtLens;
                    e.a = ExtractAttrDouble(tag, "a", 0.0);
                    e.b = ExtractAttrDouble(tag, "b", 0.0);
                    e.c = ExtractAttrDouble(tag, "c", 0.0);
                } else if (modelStr == "poly3") {
                    e.model = LfDistModel::Poly3;
                    e.k1 = ExtractAttrDouble(tag, "k1", 0.0);
                } else if (modelStr == "poly5") {
                    e.model = LfDistModel::Poly5;
                    e.k1 = ExtractAttrDouble(tag, "k1", 0.0);
                    e.k2 = ExtractAttrDouble(tag, "k2", 0.0);
                } else {
                    continue;
                }
                if (e.focal > 0.0) prof.dist.push_back(e);
            }

            // Parse <tca .../>
            tp = 0;
            while ((tp = cal.find("<tca", tp)) != std::string::npos) {
                size_t te = cal.find('>', tp);
                if (te == std::string::npos) break;
                std::string tag = cal.substr(tp, te - tp + 1);
                tp = te + 1;
                std::string modelStr;
                if (!ExtractAttr(tag, "model", modelStr)) continue;
                LfTcaEntry e;
                e.focal = ExtractAttrDouble(tag, "focal", 0.0);
                if (modelStr == "linear") {
                    e.model = LfTcaModel::Linear;
                    e.kr = ExtractAttrDouble(tag, "kr", 1.0);
                    e.kb = ExtractAttrDouble(tag, "kb", 1.0);
                } else if (modelStr == "poly3") {
                    e.model = LfTcaModel::Poly3;
                    e.vr = ExtractAttrDouble(tag, "vr", 1.0);
                    e.vb = ExtractAttrDouble(tag, "vb", 1.0);
                    e.cr = ExtractAttrDouble(tag, "cr", 0.0);
                    e.cb = ExtractAttrDouble(tag, "cb", 0.0);
                    e.br = ExtractAttrDouble(tag, "br", 0.0);
                    e.bb = ExtractAttrDouble(tag, "bb", 0.0);
                } else {
                    continue;
                }
                if (e.focal > 0.0) prof.tca.push_back(e);
            }

            // Parse <vignetting .../>
            tp = 0;
            while ((tp = cal.find("<vignetting", tp)) != std::string::npos) {
                size_t te = cal.find('>', tp);
                if (te == std::string::npos) break;
                std::string tag = cal.substr(tp, te - tp + 1);
                tp = te + 1;
                std::string modelStr;
                if (!ExtractAttr(tag, "model", modelStr) || modelStr != "pa") continue;
                LfVigEntry e;
                e.focal = ExtractAttrDouble(tag, "focal", 0.0);
                e.aperture = ExtractAttrDouble(tag, "aperture", 0.0);
                e.distance = ExtractAttrDouble(tag, "distance", 1000.0);
                e.k1 = ExtractAttrDouble(tag, "k1", 0.0);
                e.k2 = ExtractAttrDouble(tag, "k2", 0.0);
                e.k3 = ExtractAttrDouble(tag, "k3", 0.0);
                if (e.focal > 0.0 && e.aperture > 0.0) prof.vig.push_back(e);
            }

            if (!prof.dist.empty() || !prof.tca.empty() || !prof.vig.empty()) {
                std::sort(prof.dist.begin(), prof.dist.end(), [](const LfDistEntry& x, const LfDistEntry& y) {
                    return x.focal < y.focal;
                });
                std::sort(prof.tca.begin(), prof.tca.end(), [](const LfTcaEntry& x, const LfTcaEntry& y) {
                    return x.focal < y.focal;
                });
                outProfiles.push_back(std::move(prof));
            }
        }
    }

    BOOL CALLBACK InitLensfunDb(PINIT_ONCE, PVOID, PVOID*) {
        std::wstring exeDir = GetExeDirW();
        if (exeDir.empty()) return TRUE;

        const std::wstring candidates[] = {
            exeDir + L"\\mods\\raw\\lensfun",
            exeDir + L"\\..\\lensfun",
            exeDir + L"\\lensfun"
        };

        for (const std::wstring& dir : candidates) {
            std::wstring pattern = dir + L"\\*.xml";
            WIN32_FIND_DATAW fd = {};
            HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
            if (hFind == INVALID_HANDLE_VALUE) {
                continue;
            }

            int fileCount = 0;
            do {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                    ParseLensfunFile(dir + L"\\" + fd.cFileName, g_lfProfiles);
                    ++fileCount;
                }
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);

            if (fileCount > 0) {
                LogPrintf("Lensfun DB loaded from %ls: %d XML file(s), %u lens profile(s)",
                    dir.c_str(), fileCount, static_cast<unsigned>(g_lfProfiles.size()));
                break;
            }
        }
        return TRUE;
    }

    std::vector<std::string> FilterLensMatchTokens(const std::vector<std::string>& toks) {
        static const char* const kIgnored[] = {
            "f", "mm", "sony", "olympus", "om", "digital", "solutions",
            "canon", "nikon", "fujifilm", "panasonic", "lumix", "leica"
        };
        std::vector<std::string> out;
        out.reserve(toks.size());
        for (const auto& t : toks) {
            bool skip = false;
            for (const char* ig : kIgnored) {
                if (t == ig) {
                    skip = true;
                    break;
                }
            }
            if (!skip) out.push_back(t);
        }
        return out;
    }

    const LfLensProfile* MatchLensfunByQuery(const std::string& queryName, const std::string& normMake) {
        if (queryName.empty() || g_lfProfiles.empty()) return nullptr;
        const std::string normQuery = NormalizeAlnum(queryName);
        if (normQuery.empty()) return nullptr;
        const std::vector<std::string> qTokens = FilterLensMatchTokens(SplitTokens(normQuery));
        if (qTokens.empty()) return nullptr;

        const LfLensProfile* best = nullptr;
        double bestScore = 0.0;

        for (const auto& p : g_lfProfiles) {
            if (p.normModel == normQuery) {
                return &p;
            }

            const std::vector<std::string> pTokens = FilterLensMatchTokens(p.modelTokens);
            if (pTokens.empty()) continue;

            size_t matches = 0;
            for (const auto& qt : qTokens) {
                for (const auto& pt : pTokens) {
                    if (qt == pt) {
                        ++matches;
                        break;
                    }
                }
            }
            if (matches < 2) continue;

            double denom = static_cast<double>(std::max(qTokens.size(), pTokens.size()));
            double overlap = static_cast<double>(matches) / denom;
            if (overlap < 0.65) continue;

            double score = overlap * 100.0;
            if (!normMake.empty() && !p.maker.empty() &&
                (normMake.find(p.maker) != std::string::npos || p.maker.find(normMake) != std::string::npos)) {
                score += 10.0;
            }
            if (score > bestScore) {
                bestScore = score;
                best = &p;
            }
        }
        return best;
    }

    const LfLensProfile* FindBestLensfunProfile(const libraw_data_t* lr) {
        if (!lr || g_lfProfiles.empty()) return nullptr;
        std::string lensName = lr->lens.Lens;
        if (lensName.empty()) lensName = lr->lens.makernotes.Lens;

        std::string makeHint = lr->lens.LensMake;
        if (makeHint.empty()) makeHint = lr->idata.make;
        const std::string normMake = NormalizeAlnum(makeHint);

        if (const LfLensProfile* prof = MatchLensfunByQuery(lensName, normMake)) {
            return prof;
        }
        // Fallback to camera model for fixed-lens compacts (e.g., Sony RX100 / ZV-1).
        if (lr->idata.model[0] != '\0') {
            return MatchLensfunByQuery(lr->idata.model, normMake);
        }
        return nullptr;
    }

    bool InterpolateDist(const std::vector<LfDistEntry>& entries, double focal, LfDistEntry& out) {
        if (entries.empty()) return false;
        if (entries.size() == 1 || focal <= entries.front().focal) {
            out = entries.front();
            return true;
        }
        if (focal >= entries.back().focal) {
            out = entries.back();
            return true;
        }
        for (size_t i = 0; i + 1 < entries.size(); ++i) {
            const auto& e0 = entries[i];
            const auto& e1 = entries[i + 1];
            if (focal >= e0.focal && focal <= e1.focal) {
                if (e0.model != e1.model || e1.focal <= e0.focal) {
                    out = (focal - e0.focal <= e1.focal - focal) ? e0 : e1;
                    return true;
                }
                double t = (focal - e0.focal) / (e1.focal - e0.focal);
                out.model = e0.model;
                out.focal = focal;
                out.a = e0.a + (e1.a - e0.a) * t;
                out.b = e0.b + (e1.b - e0.b) * t;
                out.c = e0.c + (e1.c - e0.c) * t;
                out.k1 = e0.k1 + (e1.k1 - e0.k1) * t;
                out.k2 = e0.k2 + (e1.k2 - e0.k2) * t;
                return true;
            }
        }
        out = entries.back();
        return true;
    }

    bool InterpolateTca(const std::vector<LfTcaEntry>& entries, double focal, LfTcaEntry& out) {
        if (entries.empty()) return false;
        if (entries.size() == 1 || focal <= entries.front().focal) {
            out = entries.front();
            return true;
        }
        if (focal >= entries.back().focal) {
            out = entries.back();
            return true;
        }
        for (size_t i = 0; i + 1 < entries.size(); ++i) {
            const auto& e0 = entries[i];
            const auto& e1 = entries[i + 1];
            if (focal >= e0.focal && focal <= e1.focal) {
                if (e0.model != e1.model || e1.focal <= e0.focal) {
                    out = (focal - e0.focal <= e1.focal - focal) ? e0 : e1;
                    return true;
                }
                double t = (focal - e0.focal) / (e1.focal - e0.focal);
                out.model = e0.model;
                out.focal = focal;
                out.kr = e0.kr + (e1.kr - e0.kr) * t;
                out.kb = e0.kb + (e1.kb - e0.kb) * t;
                out.vr = e0.vr + (e1.vr - e0.vr) * t;
                out.vb = e0.vb + (e1.vb - e0.vb) * t;
                out.cr = e0.cr + (e1.cr - e0.cr) * t;
                out.cb = e0.cb + (e1.cb - e0.cb) * t;
                out.br = e0.br + (e1.br - e0.br) * t;
                out.bb = e0.bb + (e1.bb - e0.bb) * t;
                return true;
            }
        }
        out = entries.back();
        return true;
    }

    bool InterpolateVig(const std::vector<LfVigEntry>& entries, double focal, double aperture, LfVigEntry& out) {
        if (entries.empty() || focal <= 0.0 || aperture <= 0.0) return false;
        // Inverse-distance weighting in (log focal, log aperture) space, preferring far focus distance (e.g. 1000m).
        const double logF = std::log(focal);
        const double logA = std::log(aperture);
        double wSum = 0.0;
        double k1 = 0.0, k2 = 0.0, k3 = 0.0;
        for (const auto& e : entries) {
            if (e.focal <= 0.0 || e.aperture <= 0.0) continue;
            double df = std::log(e.focal) - logF;
            double da = std::log(e.aperture) - logA;
            double dist2 = df * df * 4.0 + da * da;
            double farBias = (e.distance >= 100.0) ? 1.0 : 0.25;
            double w = farBias / (dist2 + 1e-4);
            k1 += e.k1 * w;
            k2 += e.k2 * w;
            k3 += e.k3 * w;
            wSum += w;
        }
        if (wSum <= 0.0) return false;
        out.focal = focal;
        out.aperture = aperture;
        out.k1 = k1 / wSum;
        out.k2 = k2 / wSum;
        out.k3 = k3 / wSum;
        return true;
    }

    // --- Bilinear RGB sampler ---
    inline uint8_t SampleChannelBilinear(
        const uint8_t* srcBase, uint32_t w, uint32_t h, uint32_t channels, uint32_t ch, double sx, double sy) {
        if (sx < 0.0) sx = 0.0;
        if (sy < 0.0) sy = 0.0;
        double maxX = static_cast<double>(w - 1);
        double maxY = static_cast<double>(h - 1);
        if (sx > maxX) sx = maxX;
        if (sy > maxY) sy = maxY;

        int x0 = static_cast<int>(sx);
        int y0 = static_cast<int>(sy);
        int x1 = (x0 + 1 < static_cast<int>(w)) ? (x0 + 1) : x0;
        int y1 = (y0 + 1 < static_cast<int>(h)) ? (y0 + 1) : y0;
        double fx = sx - x0;
        double fy = sy - y0;

        const size_t rowStride = static_cast<size_t>(w) * channels;
        double v00 = srcBase[static_cast<size_t>(y0) * rowStride + static_cast<size_t>(x0) * channels + ch];
        double v10 = srcBase[static_cast<size_t>(y0) * rowStride + static_cast<size_t>(x1) * channels + ch];
        double v01 = srcBase[static_cast<size_t>(y1) * rowStride + static_cast<size_t>(x0) * channels + ch];
        double v11 = srcBase[static_cast<size_t>(y1) * rowStride + static_cast<size_t>(x1) * channels + ch];

        double top = v00 + (v10 - v00) * fx;
        double bot = v01 + (v11 - v01) * fx;
        int res = static_cast<int>(top + (bot - top) * fy + 0.5);
        return static_cast<uint8_t>(std::clamp(res, 0, 255));
    }

    // --- Unified correction job executed in parallel across row bands ---
    enum class CorrSource { None, DngOpcode3, SonyArw, Lensfun };

    struct ResolvedJob {
        CorrSource source = CorrSource::None;
        const uint8_t* src = nullptr;
        uint8_t* dst = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t srcChannels = 3;
        uint32_t dstStride = 0;
        int flip = 0;
        bool enableVig = true;
        double autoScale = 1.0;

        DngCorrection dng;
        SonyArwCorrection sony;
        LfDistEntry lfDist;
        LfTcaEntry lfTca;
        LfVigEntry lfVig;
        bool hasLfDist = false;
        bool hasLfTca = false;
        bool hasLfVig = false;
    };

    inline void MapOutToSensor(double ox, double oy, uint32_t W, uint32_t H, int flip, double& sx, double& sy) {
        if (flip == 3) {
            sx = (static_cast<double>(W) - 1.0) - ox;
            sy = (static_cast<double>(H) - 1.0) - oy;
        } else if (flip == 6) {
            // 90 deg CW: sw = H, sh = W
            sx = oy;
            sy = (static_cast<double>(W) - 1.0) - ox;
        } else if (flip == 5) {
            // 270 deg CW (90 CCW): sw = H, sh = W
            sx = (static_cast<double>(H) - 1.0) - oy;
            sy = ox;
        } else {
            sx = ox;
            sy = oy;
        }
    }

    inline void MapSensorToOut(double sx, double sy, uint32_t W, uint32_t H, int flip, double& ox, double& oy) {
        if (flip == 3) {
            ox = (static_cast<double>(W) - 1.0) - sx;
            oy = (static_cast<double>(H) - 1.0) - sy;
        } else if (flip == 6) {
            ox = (static_cast<double>(W) - 1.0) - sy;
            oy = sx;
        } else if (flip == 5) {
            ox = sy;
            oy = (static_cast<double>(H) - 1.0) - sx;
        } else {
            ox = sx;
            oy = sy;
        }
    }

    inline void EvalDngWarpPlane(
        const DngWarpOp& w, uint32_t planeIdx, double cpx, double cpy, double m,
        double sx, double sy, double& outSx, double& outSy) {
        const auto& pl = w.planes[(w.numPlanes == 3 && planeIdx < 3) ? planeIdx : 0];
        double dx = (sx - cpx) / m;
        double dy = (sy - cpy) / m;
        double r2 = dx * dx + dy * dy;
        double f = pl.kr[0];
        double dxt = 0.0;
        double dyt = 0.0;
        if (w.isFisheye) {
            double r = std::sqrt(r2);
            if (r > 1e-12) {
                double th = std::atan(r);
                double t2 = th * th;
                f = (th * (pl.kr[0] + t2 * (pl.kr[1] + t2 * (pl.kr[2] + t2 * pl.kr[3])))) / r;
            }
        } else {
            f = pl.kr[0] + r2 * (pl.kr[1] + r2 * (pl.kr[2] + r2 * pl.kr[3]));
            dxt = pl.kt[0] * (2.0 * dx * dy) + pl.kt[1] * (r2 + 2.0 * dx * dx);
            dyt = pl.kt[1] * (2.0 * dx * dy) + pl.kt[0] * (r2 + 2.0 * dy * dy);
        }
        outSx = cpx + m * (f * dx + dxt);
        outSy = cpy + m * (f * dy + dyt);
    }

    inline double EvalLfDistortedRadius(const LfDistEntry& d, double r) {
        switch (d.model) {
            case LfDistModel::PtLens:
                return r * (d.a * r * r * r + d.b * r * r + d.c * r + (1.0 - d.a - d.b - d.c));
            case LfDistModel::Poly3:
                return r * (d.k1 * r * r + (1.0 - d.k1));
            case LfDistModel::Poly5:
                return r * (1.0 + d.k1 * r * r + d.k2 * r * r * r * r);
            default:
                return r;
        }
    }

    double ComputeLensfunAutoScale(const ResolvedJob& job) {
        if (!job.hasLfDist) return 1.0;
        const double W = static_cast<double>(job.width);
        const double H = static_cast<double>(job.height);
        const double cx = (W - 1.0) * 0.5;
        const double cy = (H - 1.0) * 0.5;
        const double normDist = 0.5 * std::min(W, H);

        double neededScale = 1.0;
        auto checkPt = [&](double ox, double oy) {
            double dx = (ox - cx) / normDist;
            double dy = (oy - cy) / normDist;
            double r = std::hypot(dx, dy);
            if (r < 1e-6) return;
            double rd = EvalLfDistortedRadius(job.lfDist, r);
            if (rd < 1e-6) return;
            // If rd > r, distortion pulls outside the image; scaling up by rd/r crops the black edge.
            if (rd > r) {
                double s = rd / r;
                if (s > neededScale) neededScale = s;
            }
        };

        for (int i = 0; i <= 16; ++i) {
            double t = static_cast<double>(i) / 16.0;
            checkPt(t * (W - 1.0), 0.0);
            checkPt(t * (W - 1.0), H - 1.0);
            checkPt(0.0, t * (H - 1.0));
            checkPt(W - 1.0, t * (H - 1.0));
        }
        return std::clamp(neededScale, 1.0, 1.25);
    }

    double ComputeSonyRefHalfDiag(double W, double H) {
        const double longSide = std::max(W, H);
        const double shortSide = std::min(W, H);
        // Sony defines normalized radius against the 3:2 sensor half-diagonal even for 16:9 crops.
        const double refShort = std::max(shortSide, longSide * (2.0 / 3.0));
        return 0.5 * std::hypot(longSide, refShort);
    }

    double ComputeSonyAutoScale(const ResolvedJob& job) {
        if (!job.sony.hasDist) return 1.0;
        const double W = static_cast<double>(job.width);
        const double H = static_cast<double>(job.height);
        const double cx = (W - 1.0) * 0.5;
        const double cy = (H - 1.0) * 0.5;
        const double rMax = ComputeSonyRefHalfDiag(W, H);
        if (rMax <= 1.0) return 1.0;

        double neededScale = 1.0;
        auto checkPt = [&](double ox, double oy) {
            const double r = std::hypot(ox - cx, oy - cy);
            const double rho = r / rMax;
            const double distScale = 1.0 + EvalSonyKnots(job.sony.distKnots, job.sony.distCount, rho) / 16384.0;
            if (distScale > neededScale) {
                neededScale = distScale;
            }
        };

        for (int i = 0; i <= 16; ++i) {
            const double t = static_cast<double>(i) / 16.0;
            checkPt(t * (W - 1.0), 0.0);
            checkPt(t * (W - 1.0), H - 1.0);
            checkPt(0.0, t * (H - 1.0));
            checkPt(W - 1.0, t * (H - 1.0));
        }
        return std::clamp(neededScale, 1.0, 1.25);
    }

    void RenderSlice(const ResolvedJob& job, uint32_t yStart, uint32_t yEnd) {
        const uint32_t W = job.width;
        const uint32_t H = job.height;
        const uint32_t ch = job.srcChannels;
        const double Wd = static_cast<double>(W);
        const double Hd = static_cast<double>(H);

        if (job.source == CorrSource::DngOpcode3) {
            const bool rot90 = (job.flip == 5 || job.flip == 6);
            const double sw = rot90 ? Hd : Wd;
            const double sh = rot90 ? Wd : Hd;

            const double wCpx = job.dng.warp.cx * sw;
            const double wCpy = job.dng.warp.cy * sh;
            const double wM = std::hypot(std::max(wCpx, sw - wCpx), std::max(wCpy, sh - wCpy));

            const double vCpx = job.dng.vig.cx * sw;
            const double vCpy = job.dng.vig.cy * sh;
            const double vM = std::hypot(std::max(vCpx, sw - vCpx), std::max(vCpy, sh - vCpy));
            const bool doVig = job.enableVig && job.dng.vig.active && (vM > 1.0);
            const bool doWarp = job.dng.warp.active && (wM > 1.0);

            for (uint32_t y = yStart; y < yEnd; ++y) {
                uint8_t* dst = job.dst + static_cast<size_t>(y) * job.dstStride * 4;
                for (uint32_t x = 0; x < W; ++x) {
                    double sx = 0.0, sy = 0.0;
                    MapOutToSensor(static_cast<double>(x), static_cast<double>(y), W, H, job.flip, sx, sy);

                    uint8_t rVal = 0, gVal = 0, bVal = 0;
                    if (doWarp) {
                        if (ch == 3 && job.dng.warp.numPlanes == 3) {
                            double rx, ry, gx, gy, bx, by, ox, oy;
                            EvalDngWarpPlane(job.dng.warp, 0, wCpx, wCpy, wM, sx, sy, rx, ry);
                            EvalDngWarpPlane(job.dng.warp, 1, wCpx, wCpy, wM, sx, sy, gx, gy);
                            EvalDngWarpPlane(job.dng.warp, 2, wCpx, wCpy, wM, sx, sy, bx, by);
                            MapSensorToOut(rx, ry, W, H, job.flip, ox, oy);
                            rVal = SampleChannelBilinear(job.src, W, H, ch, 0, ox, oy);
                            MapSensorToOut(gx, gy, W, H, job.flip, ox, oy);
                            gVal = SampleChannelBilinear(job.src, W, H, ch, 1, ox, oy);
                            MapSensorToOut(bx, by, W, H, job.flip, ox, oy);
                            bVal = SampleChannelBilinear(job.src, W, H, ch, 2, ox, oy);
                        } else {
                            double wsx, wsy, ox, oy;
                            EvalDngWarpPlane(job.dng.warp, 0, wCpx, wCpy, wM, sx, sy, wsx, wsy);
                            MapSensorToOut(wsx, wsy, W, H, job.flip, ox, oy);
                            if (ch == 3) {
                                rVal = SampleChannelBilinear(job.src, W, H, ch, 0, ox, oy);
                                gVal = SampleChannelBilinear(job.src, W, H, ch, 1, ox, oy);
                                bVal = SampleChannelBilinear(job.src, W, H, ch, 2, ox, oy);
                            } else {
                                rVal = gVal = bVal = SampleChannelBilinear(job.src, W, H, ch, 0, ox, oy);
                            }
                        }
                    } else {
                        const uint8_t* p = job.src + (static_cast<size_t>(y) * W + x) * ch;
                        if (ch == 3) {
                            rVal = p[0]; gVal = p[1]; bVal = p[2];
                        } else {
                            rVal = gVal = bVal = p[0];
                        }
                    }

                    if (doVig) {
                        double vdx = (sx - vCpx) / vM;
                        double vdy = (sy - vCpy) / vM;
                        double r2 = vdx * vdx + vdy * vdy;
                        const double* k = job.dng.vig.k;
                        double gainD = 1.0 + r2 * (k[0] + r2 * (k[1] + r2 * (k[2] + r2 * (k[3] + r2 * k[4]))));
                        float gain = static_cast<float>(std::clamp(gainD, 0.25, 4.0));
                        ApplyVignetteGainRgb(rVal, gVal, bVal, gain);
                    }

                    dst[0] = bVal;
                    dst[1] = gVal;
                    dst[2] = rVal;
                    dst[3] = 0xFF;
                    dst += 4;
                }
            }
            return;
        }

        if (job.source == CorrSource::SonyArw) {
            const double cx = (Wd - 1.0) * 0.5;
            const double cy = (Hd - 1.0) * 0.5;
            const double rMax = ComputeSonyRefHalfDiag(Wd, Hd);
            const bool doVig = job.enableVig && job.sony.hasVig && (rMax > 1.0);

            for (uint32_t y = yStart; y < yEnd; ++y) {
                uint8_t* dst = job.dst + static_cast<size_t>(y) * job.dstStride * 4;
                const double dy = (static_cast<double>(y) - cy) / job.autoScale;

                for (uint32_t x = 0; x < W; ++x) {
                    const double dx = (static_cast<double>(x) - cx) / job.autoScale;
                    const double r = std::hypot(dx, dy);
                    const double rho = (rMax > 1.0) ? (r / rMax) : 0.0;

                    const double distScale = job.sony.hasDist
                        ? (1.0 + EvalSonyKnots(job.sony.distKnots, job.sony.distCount, rho) / 16384.0)
                        : 1.0;

                    uint8_t rVal = 0, gVal = 0, bVal = 0;
                    if (job.sony.hasDist || job.sony.hasCa) {
                        const double gx = cx + dx * distScale;
                        const double gy = cy + dy * distScale;
                        if (ch == 3 && job.sony.hasCa) {
                            const double rScale = distScale * (1.0 + EvalSonyKnots(job.sony.caRedKnots, job.sony.caCount, rho) / 2097152.0);
                            const double bScale = distScale * (1.0 + EvalSonyKnots(job.sony.caBlueKnots, job.sony.caCount, rho) / 2097152.0);
                            rVal = SampleChannelBilinear(job.src, W, H, ch, 0, cx + dx * rScale, cy + dy * rScale);
                            gVal = SampleChannelBilinear(job.src, W, H, ch, 1, gx, gy);
                            bVal = SampleChannelBilinear(job.src, W, H, ch, 2, cx + dx * bScale, cy + dy * bScale);
                        } else if (ch == 3) {
                            rVal = SampleChannelBilinear(job.src, W, H, ch, 0, gx, gy);
                            gVal = SampleChannelBilinear(job.src, W, H, ch, 1, gx, gy);
                            bVal = SampleChannelBilinear(job.src, W, H, ch, 2, gx, gy);
                        } else {
                            rVal = gVal = bVal = SampleChannelBilinear(job.src, W, H, ch, 0, gx, gy);
                        }
                    } else {
                        const uint8_t* p = job.src + (static_cast<size_t>(y) * W + x) * ch;
                        if (ch == 3) {
                            rVal = p[0]; gVal = p[1]; bVal = p[2];
                        } else {
                            rVal = gVal = bVal = p[0];
                        }
                    }

                    if (doVig) {
                        const double v = EvalSonyKnots(job.sony.vigKnots, job.sony.vigCount, rho);
                        const double ev = std::exp2(v / 8192.0 - 1.0) - 0.5;
                        const float gain = static_cast<float>(std::clamp(std::exp2(ev), 0.5, 4.0));
                        ApplyVignetteGainRgb(rVal, gVal, bVal, gain);
                    }

                    dst[0] = bVal;
                    dst[1] = gVal;
                    dst[2] = rVal;
                    dst[3] = 0xFF;
                    dst += 4;
                }
            }
            return;
        }

        // Lensfun path
        const double cx = (Wd - 1.0) * 0.5;
        const double cy = (Hd - 1.0) * 0.5;
        const double normDist = 0.5 * std::min(Wd, Hd);
        const double scaledNorm = normDist * job.autoScale;
        const double normVig2 = 0.25 * (Wd * Wd + Hd * Hd);
        const bool doVig = job.enableVig && job.hasLfVig && (normVig2 > 1.0);

        for (uint32_t y = yStart; y < yEnd; ++y) {
            uint8_t* dst = job.dst + static_cast<size_t>(y) * job.dstStride * 4;
            const double dyRaw = static_cast<double>(y) - cy;
            const double dyN = dyRaw / scaledNorm;

            for (uint32_t x = 0; x < W; ++x) {
                const double dxRaw = static_cast<double>(x) - cx;
                const double dxN = dxRaw / scaledNorm;
                const double r = std::hypot(dxN, dyN);

                uint8_t rVal = 0, gVal = 0, bVal = 0;
                if ((job.hasLfDist || job.hasLfTca) && r > 1e-9) {
                    const double rd = job.hasLfDist ? EvalLfDistortedRadius(job.lfDist, r) : r;
                    double rR = rd;
                    double rB = rd;
                    if (job.hasLfTca) {
                        if (job.lfTca.model == LfTcaModel::Linear) {
                            rR = rd * job.lfTca.kr;
                            rB = rd * job.lfTca.kb;
                        } else if (job.lfTca.model == LfTcaModel::Poly3) {
                            rR = rd * (job.lfTca.br * rd * rd + job.lfTca.cr * rd + job.lfTca.vr);
                            rB = rd * (job.lfTca.bb * rd * rd + job.lfTca.cb * rd + job.lfTca.vb);
                        }
                    }

                    const double ux = dxN / r * normDist;
                    const double uy = dyN / r * normDist;
                    const double gx = cx + ux * rd;
                    const double gy = cy + uy * rd;

                    if (ch == 3) {
                        if (job.hasLfTca) {
                            rVal = SampleChannelBilinear(job.src, W, H, ch, 0, cx + ux * rR, cy + uy * rR);
                            gVal = SampleChannelBilinear(job.src, W, H, ch, 1, gx, gy);
                            bVal = SampleChannelBilinear(job.src, W, H, ch, 2, cx + ux * rB, cy + uy * rB);
                        } else {
                            rVal = SampleChannelBilinear(job.src, W, H, ch, 0, gx, gy);
                            gVal = SampleChannelBilinear(job.src, W, H, ch, 1, gx, gy);
                            bVal = SampleChannelBilinear(job.src, W, H, ch, 2, gx, gy);
                        }
                    } else {
                        rVal = gVal = bVal = SampleChannelBilinear(job.src, W, H, ch, 0, gx, gy);
                    }
                } else {
                    const uint8_t* p = job.src + (static_cast<size_t>(y) * W + x) * ch;
                    if (ch == 3) {
                        rVal = p[0]; gVal = p[1]; bVal = p[2];
                    } else {
                        rVal = gVal = bVal = p[0];
                    }
                }

                if (doVig) {
                    const double rv2 = (dxRaw * dxRaw + dyRaw * dyRaw) / normVig2;
                    double denom = 1.0 + rv2 * (job.lfVig.k1 + rv2 * (job.lfVig.k2 + rv2 * job.lfVig.k3));
                    if (denom < 0.2) denom = 0.2;
                    float gain = static_cast<float>(std::clamp(1.0 / denom, 0.5, 4.0));
                    ApplyVignetteGainRgb(rVal, gVal, bVal, gain);
                }

                dst[0] = bVal;
                dst[1] = gVal;
                dst[2] = rVal;
                dst[3] = 0xFF;
                dst += 4;
            }
        }
    }

    struct WorkerTask {
        const ResolvedJob* job;
        uint32_t yStart;
        uint32_t yEnd;
    };

    DWORD WINAPI WorkerThreadProc(LPVOID param) {
        const auto* t = static_cast<const WorkerTask*>(param);
        RenderSlice(*t->job, t->yStart, t->yEnd);
        return 0;
    }

    void DispatchParallel(const ResolvedJob& job) {
        uint32_t numThreads = 1;
        if (job.height >= 256) {
            SYSTEM_INFO si = {};
            GetSystemInfo(&si);
            numThreads = std::clamp(static_cast<uint32_t>(si.dwNumberOfProcessors), 1u, 8u);
        }

        if (numThreads <= 1) {
            RenderSlice(job, 0, job.height);
            return;
        }

        WorkerTask tasks[8] = {};
        HANDLE handles[7] = {};
        uint32_t spawned = 0;

        for (uint32_t i = 0; i < numThreads; ++i) {
            tasks[i].job = &job;
            tasks[i].yStart = (job.height * i) / numThreads;
            tasks[i].yEnd = (job.height * (i + 1)) / numThreads;
        }

        for (uint32_t i = 1; i < numThreads; ++i) {
            HANDLE h = CreateThread(nullptr, 0, WorkerThreadProc, &tasks[i], 0, nullptr);
            if (h) {
                handles[spawned++] = h;
            } else {
                RenderSlice(job, tasks[i].yStart, tasks[i].yEnd);
            }
        }

        RenderSlice(job, tasks[0].yStart, tasks[0].yEnd);
        if (spawned > 0) {
            WaitForMultipleObjects(spawned, handles, TRUE, INFINITE);
            for (uint32_t i = 0; i < spawned; ++i) {
                CloseHandle(handles[i]);
            }
        }
    }
} // namespace

bool ApplyLensCorrectionToYtImage(
    const libraw_data_t* lr,
    const uint8_t* srcRgb,
    uint32_t width,
    uint32_t height,
    uint32_t srcChannels,
    uint8_t* dstBgrx,
    uint32_t dstStridePixels,
    const LensCorrectionOptions& opts) {

    if (!opts.enable || !lr || !srcRgb || !dstBgrx || width == 0 || height == 0 ||
        (srcChannels != 1 && srcChannels != 3) || dstStridePixels < width) {
        return false;
    }

    InitOnceExecuteOnce(&g_lutOnce, InitSrgbLuts, nullptr, nullptr);

    ResolvedJob job;
    job.src = srcRgb;
    job.dst = dstBgrx;
    job.width = width;
    job.height = height;
    job.srcChannels = srcChannels;
    job.dstStride = dstStridePixels;
    job.flip = lr->sizes.flip;
    job.enableVig = opts.enableVignetting;

    std::string profileLabel;

    // Priority 1: Embedded DNG OpcodeList3 (zero external files needed)
    DngCorrection dng = ParseDngOpcodeList3(lr);
    if (dng.hasAny && (dng.warp.active || (opts.enableVignetting && dng.vig.active))) {
        job.source = CorrSource::DngOpcode3;
        job.dng = dng;
        profileLabel = "DNG-OpcodeList3";
    } else {
        // Priority 2: Embedded Sony ARW SubIFD lens correction (0x7032 / 0x7035 / 0x7037)
        SonyArwCorrection sony = ParseSonyArwCorrection(lr, opts);
        if (sony.hasAny && (sony.hasDist || sony.hasCa || (opts.enableVignetting && sony.hasVig))) {
            job.source = CorrSource::SonyArw;
            job.sony = sony;
            job.autoScale = opts.autoScale ? ComputeSonyAutoScale(job) : 1.0;
            profileLabel = "Sony-ARW-SubIFD";
        } else {
            // Priority 3: Lensfun XML database in <Picasa3>\mods\raw\lensfun (if present)
            InitOnceExecuteOnce(&g_lfOnce, InitLensfunDb, nullptr, nullptr);
            const LfLensProfile* prof = FindBestLensfunProfile(lr);
            if (prof) {
                const double focal = lr->other.focal_len;
                const double aperture = lr->other.aperture;
                job.hasLfDist = InterpolateDist(prof->dist, focal, job.lfDist);
                job.hasLfTca = InterpolateTca(prof->tca, focal, job.lfTca);
                job.hasLfVig = opts.enableVignetting && InterpolateVig(prof->vig, focal, aperture, job.lfVig);
                if (job.hasLfDist || job.hasLfTca || job.hasLfVig) {
                    job.source = CorrSource::Lensfun;
                    job.autoScale = opts.autoScale ? ComputeLensfunAutoScale(job) : 1.0;
                    profileLabel = prof->model;
                }
            }
        }
    }

    if (job.source == CorrSource::None) {
        const char* lensLog = lr->lens.Lens[0] ? lr->lens.Lens : lr->lens.makernotes.Lens;
        LogVerbosePrintf("LensCorr: none for make=\"%s\" model=\"%s\" lens=\"%s\"",
            lr->idata.make, lr->idata.model, lensLog);
        return false;
    }

    const ULONGLONG t0 = GetTickCount64();
    DispatchParallel(job);
    const ULONGLONG ms = GetTickCount64() - t0;

    const char* srcLabel = "Lensfun";
    int distFlag = job.hasLfDist ? 1 : 0;
    int tcaFlag = job.hasLfTca ? 1 : 0;
    int vigFlag = job.hasLfVig ? 1 : 0;
    if (job.source == CorrSource::DngOpcode3) {
        srcLabel = "DNG";
        distFlag = job.dng.warp.active ? 1 : 0;
        tcaFlag = (job.dng.warp.numPlanes == 3) ? 1 : 0;
        vigFlag = (job.enableVig && job.dng.vig.active) ? 1 : 0;
    } else if (job.source == CorrSource::SonyArw) {
        srcLabel = "Sony-ARW";
        distFlag = job.sony.hasDist ? 1 : 0;
        tcaFlag = job.sony.hasCa ? 1 : 0;
        vigFlag = (job.enableVig && job.sony.hasVig) ? 1 : 0;
    }

    LogVerbosePrintf("LensCorr: %s \"%s\" in %llums (dist=%d tca=%d vig=%d scale=%.3f)",
        srcLabel,
        profileLabel.c_str(),
        static_cast<unsigned long long>(ms),
        distFlag,
        tcaFlag,
        vigFlag,
        job.autoScale);
    return true;
}
