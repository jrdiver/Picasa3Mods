#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>
#include "ffmpeg_export.h"
#include "log.h"

namespace {
    constexpr int kExportResultOk = 0;
    constexpr int kExportResultError = -1;
    constexpr int kExportResultCancelled = 0xF4242;
    constexpr size_t kStderrTailCap = 4096;

    bool g_ffmpegConfigured = false;
    bool g_exportHooksReady = false;
    uintptr_t g_reportProgressAddr = 0;
    uintptr_t g_cancelEventPtrAddr = 0;
    std::wstring g_activeIniPath;
    std::wstring g_resolvedFfmpegPath;
    __declspec(thread) void* t_exportProgressCtx = nullptr;

    std::wstring GetExeDirectory() {
        wchar_t buf[MAX_PATH] = {};
        DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
        if (len == 0 || len >= MAX_PATH) {
            return L"";
        }
        std::wstring path(buf, len);
        size_t pos = path.find_last_of(L"\\/");
        return (pos == std::wstring::npos) ? L"" : path.substr(0, pos);
    }

    std::wstring GetLocalAppDataDir() {
        wchar_t buf[MAX_PATH] = {};
        DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
        if (len == 0 || len >= MAX_PATH) {
            return L"";
        }
        return std::wstring(buf, len);
    }

    bool FileExistsW(const std::wstring& path) {
        if (path.empty()) return false;
        DWORD attr = GetFileAttributesW(path.c_str());
        return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
    }

    std::string WideToUtf8(const std::wstring& w) {
        if (w.empty()) return "";
        int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        if (needed <= 0) return "";
        std::string out(needed, '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), &out[0], needed, nullptr, nullptr);
        return out;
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

    std::string TrimAscii(std::string s) {
        auto isWs = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
        while (!s.empty() && isWs(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
        while (!s.empty() && isWs(static_cast<unsigned char>(s.back()))) s.pop_back();
        return s;
    }

    std::wstring TrimWide(std::wstring s) {
        auto isWs = [](wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; };
        while (!s.empty() && isWs(s.front())) s.erase(s.begin());
        while (!s.empty() && isWs(s.back())) s.pop_back();
        return s;
    }

    std::wstring ReadIniString(const std::wstring& iniPath, const wchar_t* section, const wchar_t* key, const wchar_t* defVal) {
        wchar_t buf[1024] = {};
        GetPrivateProfileStringW(section, key, defVal, buf, static_cast<DWORD>(std::size(buf)), iniPath.c_str());
        return TrimWide(buf);
    }

    int ReadIniInt(const std::wstring& iniPath, const wchar_t* section, const wchar_t* key, int defVal) {
        return static_cast<int>(GetPrivateProfileIntW(section, key, defVal, iniPath.c_str()));
    }

    void EnsureDefaultIniExists(const std::wstring& iniPath) {
        if (FileExistsW(iniPath)) return;

        size_t pos = iniPath.find_last_of(L"\\/");
        if (pos != std::wstring::npos) {
            std::wstring dir = iniPath.substr(0, pos);
            CreateDirectoryW(dir.c_str(), nullptr);
        }

        static const char kDefaultIni[] =
            "; PicasaMod configuration\r\n"
            "; Changes under [Export] are reloaded automatically on every export (no restart needed).\r\n"
            "; Note: Changing VerboseLog or Engine requires restarting Picasa 3.\r\n"
            "\r\n"
            "[General]\r\n"
            "; 1 = enable detailed DirectShow graph/hook tracing in %TEMP%\\PicasaMod_*.log\r\n"
            "VerboseLog=0\r\n"
            "\r\n"
            "[Export]\r\n"
            "; ffmpeg = modern MP4 export using ffmpeg.exe (falls back to wmv if ffmpeg.exe is missing)\r\n"
            "; wmv    = Picasa legacy LAV + WM ASF Writer export\r\n"
            "Engine=ffmpeg\r\n"
            "\r\n"
            "; Optional explicit path to ffmpeg.exe. Leave blank to auto-detect:\r\n"
            ";   1) <Picasa3>\\mods\\ffmpeg\\ffmpeg.exe\r\n"
            ";   2) %LOCALAPPDATA%\\PicasaMod\\ffmpeg\\ffmpeg.exe\r\n"
            ";   3) ffmpeg.exe in PATH\r\n"
            "FfmpegPath=\r\n"
            "\r\n"
            "; Encoding mode: h264 | hevc | copy\r\n"
            "; copy = instant lossless stream copy (falls back to h264 if rotated or incompatible with MP4)\r\n"
            "Mode=h264\r\n"
            "\r\n"
            "; Constant Rate Factor for h264/hevc (lower = higher quality, 18-23 typical)\r\n"
            "Crf=18\r\n"
            "\r\n"
            "; libx264/libx265 speed preset (ultrafast..veryslow)\r\n"
            "Preset=medium\r\n"
            "\r\n"
            "; Audio bitrate for AAC (e.g. 192k), or \"copy\" to keep the original audio stream\r\n"
            "AudioBitrate=192k\r\n"
            "\r\n"
            "; 1 = convert non-square pixel aspect ratios (e.g. 16:9 anamorphic DVD rips) to square pixels\r\n"
            "SquarePixels=1\r\n"
            "\r\n"
            "; Maximum output height in pixels (0 = keep original resolution)\r\n"
            "MaxHeight=0\r\n"
            "\r\n"
            "; 1 = copy original file creation/modified timestamps to the exported MP4\r\n"
            "KeepFileTimestamps=1\r\n"
            "\r\n"
            "; Optional extra FFmpeg output arguments appended before -f mp4\r\n"
            "ExtraArgs=\r\n"
            "\r\n"
            "[Raw]\r\n"
            "; 1 = decode RAW files with LibRaw 0.22.3 (mods\\raw\\libraw.dll), 0 = Picasa legacy dcraw v9.19\r\n"
            "EnableLibRaw=1\r\n"
            "; 1 = use camera As-Shot white balance, 0 = auto white balance\r\n"
            "UseCameraWB=1\r\n"
            "; 0 = preserve dark exposures/night skies (recommended), 1 = dcraw auto brightness\r\n"
            "AutoBright=0\r\n"
            "; Highlight recovery: 0=clip (default, clean neutral whites), 1=unclip, 2=blend, 3-9=rebuild\r\n"
            "HighlightMode=0\r\n"
            "; Pre-demosaic FBDD noise reduction: 0=off, 1=light (default), 2=full\r\n"
            "FbddNoiseReduction=1\r\n"
            "; Wavelet denoise threshold (0 = off, try 100-400 for grainy high-ISO shots)\r\n"
            "WaveletDenoise=0\r\n"
            "; Demosaic quality: 0=linear, 2=PPG (default, fast), 3=AHD, 11=DHT, 12=AAHD\r\n"
            "DemosaicQuality=2\r\n"
            "; 1 = faster half-size RAW decode, 0 = full resolution\r\n"
            "HalfSize=0\r\n"
            "; 1 = fast half-size decode for thumbnails/edit previews (full-res kept for export/100% zoom)\r\n"
            "PreviewHalfSize=1\r\n"
            "; 1 = apply DNG OpcodeList3 or Lensfun XML lens corrections (mods\\raw\\lensfun\\*.xml)\r\n"
            "LensCorrection=1\r\n"
            "; 1 = apply radial vignetting correction in linear light\r\n"
            "LensVignetting=1\r\n"
            "; 1 = auto-zoom slightly to eliminate black edges after distortion correction\r\n"
            "LensAutoScale=1\r\n"
            "; 1 = match decoded RAW tone curve toward embedded camera JPEG preview (clamped for night shots)\r\n"
            "MatchCameraLook=1\r\n"
            "; Manual exposure bias in EV (-3.0 to +3.0, added on top of camera baseline exposure)\r\n"
            "ExposureEV=0.0\r\n"
            "; 1 = use persistent 64-bit out-of-process LibRaw helper (mods\\raw\\x64\\picasa_raw_helper64.exe)\r\n"
            "Use64BitHelper=1\r\n"
            "; Idle seconds before the 64-bit RAW helper exits automatically (0 = keep alive while Picasa runs)\r\n"
            "HelperIdleExitSeconds=60\r\n"
            "; Maximum concurrent normal-size RAW decodes inside the 64-bit helper (1-8)\r\n"
            "HelperMaxConcurrent=3\r\n";

        HANDLE hFile = CreateFileW(iniPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(hFile, kDefaultIni, static_cast<DWORD>(sizeof(kDefaultIni) - 1), &written, nullptr);
            CloseHandle(hFile);
            LogPrintf("FFmpegExport: created default config at %s", WideToUtf8(iniPath).c_str());
        } else {
            DWORD err = GetLastError();
            if (err != ERROR_FILE_EXISTS) {
                LogPrintf("FFmpegExport: failed to create config at %s (err=%lu)",
                    WideToUtf8(iniPath).c_str(), err);
            }
        }
    }

    std::wstring DetermineIniPath() {
        std::wstring localAppData = GetLocalAppDataDir();
        std::wstring primary = localAppData.empty() ? L"" : (localAppData + L"\\PicasaMod\\PicasaMod.ini");
        std::wstring exeDir = GetExeDirectory();
        std::wstring fallback = exeDir.empty() ? L"" : (exeDir + L"\\PicasaMod.ini");

        if (!primary.empty() && FileExistsW(primary)) {
            return primary;
        }
        if (!fallback.empty() && FileExistsW(fallback)) {
            return fallback;
        }
        if (!primary.empty()) {
            EnsureDefaultIniExists(primary);
            return primary;
        }
        return fallback;
    }

    FfmpegExportConfig LoadExportConfig(const std::wstring& iniPath) {
        FfmpegExportConfig cfg;
        if (iniPath.empty() || !FileExistsW(iniPath)) {
            return cfg;
        }

        cfg.engine = TrimAscii(WideToUtf8(ReadIniString(iniPath, L"Export", L"Engine", L"ffmpeg")));
        cfg.ffmpegPath = ReadIniString(iniPath, L"Export", L"FfmpegPath", L"");
        cfg.mode = TrimAscii(WideToUtf8(ReadIniString(iniPath, L"Export", L"Mode", L"h264")));
        cfg.crf = ReadIniInt(iniPath, L"Export", L"Crf", 18);
        if (cfg.crf < 0) cfg.crf = 0;
        if (cfg.crf > 51) cfg.crf = 51;
        cfg.preset = TrimAscii(WideToUtf8(ReadIniString(iniPath, L"Export", L"Preset", L"medium")));
        if (cfg.preset.empty()) cfg.preset = "medium";
        cfg.audioBitrate = TrimAscii(WideToUtf8(ReadIniString(iniPath, L"Export", L"AudioBitrate", L"192k")));
        if (cfg.audioBitrate.empty()) cfg.audioBitrate = "192k";
        cfg.squarePixels = ReadIniInt(iniPath, L"Export", L"SquarePixels", 1) != 0;
        cfg.maxHeight = ReadIniInt(iniPath, L"Export", L"MaxHeight", 0);
        if (cfg.maxHeight < 0) cfg.maxHeight = 0;
        cfg.keepFileTimestamps = ReadIniInt(iniPath, L"Export", L"KeepFileTimestamps", 1) != 0;
        cfg.extraArgs = ReadIniString(iniPath, L"Export", L"ExtraArgs", L"");
        return cfg;
    }

    std::wstring ResolveFfmpegPath(const FfmpegExportConfig& cfg) {
        if (!cfg.ffmpegPath.empty() && FileExistsW(cfg.ffmpegPath)) {
            return cfg.ffmpegPath;
        }

        std::wstring exeDir = GetExeDirectory();
        if (!exeDir.empty()) {
            std::wstring candMod = exeDir + L"\\mods\\ffmpeg\\ffmpeg.exe";
            if (FileExistsW(candMod)) return candMod;
        }

        std::wstring localAppData = GetLocalAppDataDir();
        if (!localAppData.empty()) {
            std::wstring cand3 = localAppData + L"\\PicasaMod\\ffmpeg\\ffmpeg.exe";
            if (FileExistsW(cand3)) return cand3;
        }

        wchar_t found[MAX_PATH] = {};
        DWORD n = SearchPathW(nullptr, L"ffmpeg.exe", nullptr, MAX_PATH, found, nullptr);
        if (n > 0 && n < MAX_PATH && FileExistsW(found)) {
            return std::wstring(found, n);
        }

        return L"";
    }

    // Calls Picasa's ReportProgress (0x00415610):
    // EAX = statusText (nullable), [ESP+4] = progressCtx, [ESP+8..0xF] = double fraction, ret 0xC.
    static __declspec(noinline) int CallPicasaReportProgress(
        uintptr_t fnAddr, void* progressCtx, const char* statusText, double fraction) {
        if (!fnAddr || !progressCtx) return 0;
        uint32_t lo = 0;
        uint32_t hi = 0;
        std::memcpy(&lo, &fraction, 4);
        std::memcpy(&hi, reinterpret_cast<const uint8_t*>(&fraction) + 4, 4);
        int result = 0;
        __asm {
            push ecx
            push edx
            push hi
            push lo
            push progressCtx
            mov eax, statusText
            call fnAddr
            pop edx
            pop ecx
            mov result, eax
        }
        return result;
    }

    bool IsGlobalCancelSignaled() {
        if (!g_cancelEventPtrAddr) return false;
        auto* pHandle = reinterpret_cast<HANDLE*>(g_cancelEventPtrAddr);
        HANDLE h = *pHandle;
        if (!h) return false;
        DWORD wait = WaitForSingleObject(h, 0);
        return (wait == WAIT_OBJECT_0);
    }

    struct StderrReaderState {
        HANDLE hRead = nullptr;
        std::atomic<int64_t> durationUs{ 0 };
        std::string tail;
        std::string lineBuf;
    };

    void ParseDurationFromLine(const std::string& line, std::atomic<int64_t>& outDurationUs) {
        if (outDurationUs.load(std::memory_order_relaxed) > 0) return;
        const char* tag = "Duration: ";
        const char* pos = std::strstr(line.c_str(), tag);
        if (!pos) return;
        pos += std::strlen(tag);
        unsigned int hh = 0, mm = 0, ss = 0, cs = 0;
        if (sscanf_s(pos, "%u:%u:%u.%u", &hh, &mm, &ss, &cs) >= 3) {
            int64_t us = (static_cast<int64_t>(hh) * 3600 +
                          static_cast<int64_t>(mm) * 60 +
                          static_cast<int64_t>(ss)) * 1000000LL;
            if (cs < 100) {
                us += static_cast<int64_t>(cs) * 10000LL;
            } else {
                // Handle millisecond precision if emitted (e.g. .123)
                us += static_cast<int64_t>(cs) * 1000LL;
            }
            if (us > 0) {
                outDurationUs.store(us, std::memory_order_relaxed);
            }
        }
    }

    DWORD WINAPI StderrReaderThread(LPVOID param) {
        auto* state = static_cast<StderrReaderState*>(param);
        char buf[1024];
        DWORD bytesRead = 0;
        while (ReadFile(state->hRead, buf, sizeof(buf), &bytesRead, nullptr) && bytesRead > 0) {
            state->tail.append(buf, bytesRead);
            if (state->tail.size() > kStderrTailCap) {
                state->tail.erase(0, state->tail.size() - kStderrTailCap);
            }
            for (DWORD i = 0; i < bytesRead; ++i) {
                char c = buf[i];
                if (c == '\r' || c == '\n') {
                    if (!state->lineBuf.empty()) {
                        ParseDurationFromLine(state->lineBuf, state->durationUs);
                        state->lineBuf.clear();
                    }
                } else if (state->lineBuf.size() < 512) {
                    state->lineBuf.push_back(c);
                }
            }
        }
        if (!state->lineBuf.empty()) {
            ParseDurationFromLine(state->lineBuf, state->durationUs);
            state->lineBuf.clear();
        }
        return 0;
    }

    bool ParseProgressLine(const std::string& line, int64_t& outTimeUs) {
        if (std::strncmp(line.c_str(), "out_time_us=", 12) == 0) {
            const char* val = line.c_str() + 12;
            if (std::strcmp(val, "N/A") == 0) return false;
            int64_t parsed = _strtoi64(val, nullptr, 10);
            if (parsed >= 0) {
                outTimeUs = parsed;
                return true;
            }
        } else if (std::strncmp(line.c_str(), "out_time_ms=", 12) == 0) {
            // Note: FFmpeg emits microseconds under out_time_ms on most builds.
            const char* val = line.c_str() + 12;
            if (std::strcmp(val, "N/A") == 0) return false;
            int64_t parsed = _strtoi64(val, nullptr, 10);
            if (parsed >= 0) {
                outTimeUs = parsed;
                return true;
            }
        }
        return false;
    }

    std::wstring QuoteArg(const std::wstring& s) {
        return L"\"" + s + L"\"";
    }

    std::wstring FormatSeconds(double sec) {
        wchar_t buf[64] = {};
        swprintf_s(buf, L"%.6f", sec);
        return buf;
    }

    std::wstring BuildFfmpegCommandLine(
        const std::wstring& ffmpegExe,
        const FfmpegExportConfig& cfg,
        const std::string& effectiveMode,
        const std::wstring& srcW,
        const std::wstring& dstW,
        int64_t markStart100ns,
        int64_t markEnd100ns,
        int rotation) {

        std::wstring cmd;
        cmd.reserve(1024);
        cmd += QuoteArg(ffmpegExe);
        cmd += L" -y -hide_banner -loglevel info -nostats -progress pipe:1";

        double startSec = (markStart100ns > 0) ? (static_cast<double>(markStart100ns) / 10000000.0) : 0.0;
        double endSec = (markEnd100ns > 0) ? (static_cast<double>(markEnd100ns) / 10000000.0) : -1.0;

        if (markStart100ns > 0) {
            cmd += L" -ss ";
            cmd += FormatSeconds(startSec);
        }

        cmd += L" -i ";
        cmd += QuoteArg(srcW);

        if (endSec > 0.0 && endSec > startSec) {
            cmd += L" -t ";
            cmd += FormatSeconds(endSec - startSec);
        }

        cmd += L" -map 0:v:0 -map 0:a:0? -map_metadata 0";

        if (_stricmp(effectiveMode.c_str(), "copy") == 0) {
            cmd += L" -c copy";
        } else {
            std::wstring vf;
            if (cfg.squarePixels) {
                vf = L"scale=trunc(if(gt(sar\\,0)\\,iw*sar\\,iw)/2)*2:trunc(ih/2)*2,setsar=1";
            } else {
                vf = L"scale=trunc(iw/2)*2:trunc(ih/2)*2";
            }
            if (cfg.maxHeight > 0) {
                wchar_t mhBuf[64] = {};
                swprintf_s(mhBuf, L",scale=-2:'min(ih,%d)'", cfg.maxHeight);
                vf += mhBuf;
            }
            if (rotation == 1) {
                vf += L",transpose=1";
            } else if (rotation == 2) {
                vf += L",transpose=2,transpose=2";
            } else if (rotation == 3) {
                vf += L",transpose=2";
            }

            cmd += L" -vf ";
            cmd += QuoteArg(vf);

            if (_stricmp(effectiveMode.c_str(), "hevc") == 0) {
                cmd += L" -c:v libx265 -preset ";
                cmd += Utf8OrAnsiToWide(cfg.preset.c_str());
                wchar_t crfBuf[32] = {};
                swprintf_s(crfBuf, L" -crf %d -pix_fmt yuv420p -tag:v hvc1", cfg.crf);
                cmd += crfBuf;
            } else {
                cmd += L" -c:v libx264 -preset ";
                cmd += Utf8OrAnsiToWide(cfg.preset.c_str());
                wchar_t crfBuf[32] = {};
                swprintf_s(crfBuf, L" -crf %d -pix_fmt yuv420p", cfg.crf);
                cmd += crfBuf;
            }

            if (_stricmp(cfg.audioBitrate.c_str(), "copy") == 0) {
                cmd += L" -c:a copy";
            } else {
                cmd += L" -c:a aac -b:a ";
                cmd += Utf8OrAnsiToWide(cfg.audioBitrate.c_str());
            }
        }

        if (!cfg.extraArgs.empty()) {
            cmd += L" ";
            cmd += cfg.extraArgs;
        }

        cmd += L" -f mp4 -movflags +faststart ";
        cmd += QuoteArg(dstW);
        return cmd;
    }

    bool CopyFileTimestamps(const std::wstring& srcW, const std::wstring& dstW) {
        HANDLE hSrc = CreateFileW(srcW.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hSrc == INVALID_HANDLE_VALUE) {
            return false;
        }
        FILETIME ftCreate = {}, ftAccess = {}, ftWrite = {};
        BOOL got = GetFileTime(hSrc, &ftCreate, &ftAccess, &ftWrite);
        CloseHandle(hSrc);
        if (!got) {
            return false;
        }

        HANDLE hDst = CreateFileW(dstW.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hDst == INVALID_HANDLE_VALUE) {
            return false;
        }
        BOOL set = SetFileTime(hDst, &ftCreate, &ftAccess, &ftWrite);
        CloseHandle(hDst);
        return set != FALSE;
    }

    bool GetOutputFileSize(const std::wstring& dstW, int64_t& outSize) {
        WIN32_FILE_ATTRIBUTE_DATA data = {};
        if (!GetFileAttributesExW(dstW.c_str(), GetFileExInfoStandard, &data)) {
            return false;
        }
        ULARGE_INTEGER sz;
        sz.LowPart = data.nFileSizeLow;
        sz.HighPart = data.nFileSizeHigh;
        outSize = static_cast<int64_t>(sz.QuadPart);
        return true;
    }

    int ExecuteFfmpegOnce(
        const std::wstring& cmdLineIn,
        const std::wstring& dstW,
        int64_t knownDurationUs,
        void* progressCtx,
        DWORD& outExitCode,
        std::string& outStderrTail) {

        outExitCode = static_cast<DWORD>(-1);
        outStderrTail.clear();

        SECURITY_ATTRIBUTES sa = {};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;

        HANDLE hStdoutRead = nullptr, hStdoutWrite = nullptr;
        HANDLE hStderrRead = nullptr, hStderrWrite = nullptr;
        if (!CreatePipe(&hStdoutRead, &hStdoutWrite, &sa, 0)) {
            LogPrintf("FFmpegExport: CreatePipe(stdout) failed (err=%lu)", GetLastError());
            return kExportResultError;
        }
        if (!CreatePipe(&hStderrRead, &hStderrWrite, &sa, 0)) {
            LogPrintf("FFmpegExport: CreatePipe(stderr) failed (err=%lu)", GetLastError());
            CloseHandle(hStdoutRead);
            CloseHandle(hStdoutWrite);
            return kExportResultError;
        }

        SetHandleInformation(hStdoutRead, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(hStderrRead, HANDLE_FLAG_INHERIT, 0);

        HANDLE hNulIn = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
            &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = (hNulIn != INVALID_HANDLE_VALUE) ? hNulIn : INVALID_HANDLE_VALUE;
        si.hStdOutput = hStdoutWrite;
        si.hStdError = hStderrWrite;

        PROCESS_INFORMATION pi = {};
        std::vector<wchar_t> cmdBuf(cmdLineIn.begin(), cmdLineIn.end());
        cmdBuf.push_back(L'\0');

        BOOL started = CreateProcessW(
            nullptr,
            cmdBuf.data(),
            nullptr,
            nullptr,
            TRUE,
            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
            nullptr,
            nullptr,
            &si,
            &pi);

        // Close parent copies of child write handles immediately so ReadFile/PeekNamedPipe sees EOF on exit.
        CloseHandle(hStdoutWrite);
        CloseHandle(hStderrWrite);
        if (hNulIn != INVALID_HANDLE_VALUE) {
            CloseHandle(hNulIn);
        }

        if (!started) {
            DWORD err = GetLastError();
            LogPrintf("FFmpegExport: CreateProcessW failed (err=%lu)", err);
            CloseHandle(hStdoutRead);
            CloseHandle(hStderrRead);
            return kExportResultError;
        }

        StderrReaderState stderrState;
        stderrState.hRead = hStderrRead;
        HANDLE hStderrThread = CreateThread(nullptr, 0, StderrReaderThread, &stderrState, 0, nullptr);

        bool cancelled = false;
        std::string stdoutLine;
        int64_t lastOutTimeUs = 0;
        ULONGLONG lastProgressTick = 0;

        char readBuf[1024];
        bool stdoutOpen = true;
        while (stdoutOpen) {
            if (IsGlobalCancelSignaled()) {
                cancelled = true;
                break;
            }

            DWORD avail = 0;
            if (!PeekNamedPipe(hStdoutRead, nullptr, 0, nullptr, &avail, nullptr)) {
                break;
            }

            if (avail > 0) {
                DWORD toRead = (avail < sizeof(readBuf)) ? avail : static_cast<DWORD>(sizeof(readBuf));
                DWORD bytesRead = 0;
                if (!ReadFile(hStdoutRead, readBuf, toRead, &bytesRead, nullptr) || bytesRead == 0) {
                    stdoutOpen = false;
                    break;
                }
                for (DWORD i = 0; i < bytesRead; ++i) {
                    char c = readBuf[i];
                    if (c == '\r' || c == '\n') {
                        if (!stdoutLine.empty()) {
                            int64_t parsedUs = 0;
                            if (ParseProgressLine(stdoutLine, parsedUs) && parsedUs > lastOutTimeUs) {
                                lastOutTimeUs = parsedUs;
                            }
                            stdoutLine.clear();
                        }
                    } else if (stdoutLine.size() < 256) {
                        stdoutLine.push_back(c);
                    }
                }
            } else {
                DWORD wait = WaitForSingleObject(pi.hProcess, 50);
                if (wait == WAIT_OBJECT_0) {
                    // Drain any remaining bytes on stdout.
                    while (PeekNamedPipe(hStdoutRead, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                        DWORD toRead = (avail < sizeof(readBuf)) ? avail : static_cast<DWORD>(sizeof(readBuf));
                        DWORD bytesRead = 0;
                        if (!ReadFile(hStdoutRead, readBuf, toRead, &bytesRead, nullptr) || bytesRead == 0) break;
                        for (DWORD i = 0; i < bytesRead; ++i) {
                            char c = readBuf[i];
                            if (c == '\r' || c == '\n') {
                                if (!stdoutLine.empty()) {
                                    int64_t parsedUs = 0;
                                    if (ParseProgressLine(stdoutLine, parsedUs) && parsedUs > lastOutTimeUs) {
                                        lastOutTimeUs = parsedUs;
                                    }
                                    stdoutLine.clear();
                                }
                            } else if (stdoutLine.size() < 256) {
                                stdoutLine.push_back(c);
                            }
                        }
                    }
                    break;
                }
            }

            ULONGLONG now = GetTickCount64();
            if (now - lastProgressTick >= 100) {
                lastProgressTick = now;
                int64_t targetUs = (knownDurationUs > 0) ? knownDurationUs : stderrState.durationUs.load(std::memory_order_relaxed);
                double frac = 0.0;
                if (targetUs > 0 && lastOutTimeUs > 0) {
                    frac = static_cast<double>(lastOutTimeUs) / static_cast<double>(targetUs);
                    frac = std::clamp(frac, 0.0, 0.99);
                }
                if (CallPicasaReportProgress(g_reportProgressAddr, progressCtx, nullptr, frac) != 0) {
                    cancelled = true;
                    break;
                }
            }
        }

        if (cancelled) {
            LogPrintf("FFmpegExport: cancelled by user, terminating ffmpeg.exe");
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 5000);
        } else {
            WaitForSingleObject(pi.hProcess, INFINITE);
            GetExitCodeProcess(pi.hProcess, &outExitCode);
        }

        CloseHandle(hStdoutRead);
        if (hStderrThread) {
            WaitForSingleObject(hStderrThread, 5000);
            CloseHandle(hStderrThread);
        }
        CloseHandle(hStderrRead);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);

        outStderrTail = std::move(stderrState.tail);

        if (cancelled) {
            DeleteFileW(dstW.c_str());
            return kExportResultCancelled;
        }
        return (outExitCode == 0) ? kExportResultOk : kExportResultError;
    }
} // namespace

std::wstring GetFfmpegResolvedPath() {
    return g_resolvedFfmpegPath;
}

std::wstring GetActiveIniPath() {
    if (g_activeIniPath.empty()) {
        g_activeIniPath = DetermineIniPath();
    }
    return g_activeIniPath;
}

bool InitFfmpegExport() {
    g_activeIniPath = DetermineIniPath();
    FfmpegExportConfig cfg = LoadExportConfig(g_activeIniPath);

    LogVerbosePrintf("FFmpegExport: config=%s engine=%s mode=%s crf=%d preset=%s audio=%s squarePixels=%d maxHeight=%d",
        WideToUtf8(g_activeIniPath).c_str(),
        cfg.engine.c_str(),
        cfg.mode.c_str(),
        cfg.crf,
        cfg.preset.c_str(),
        cfg.audioBitrate.c_str(),
        cfg.squarePixels ? 1 : 0,
        cfg.maxHeight);

    if (_stricmp(cfg.engine.c_str(), "ffmpeg") != 0) {
        g_ffmpegConfigured = false;
        g_resolvedFfmpegPath.clear();
        LogPrintf("FFmpegExport: Engine=%s -> using Picasa legacy WMV export", cfg.engine.c_str());
        return false;
    }

    g_resolvedFfmpegPath = ResolveFfmpegPath(cfg);
    if (g_resolvedFfmpegPath.empty()) {
        g_ffmpegConfigured = false;
        LogPrintf("FFmpegExport: ffmpeg.exe not found -> falling back to Picasa legacy WMV export");
        return false;
    }

    g_ffmpegConfigured = true;
    LogPrintf("FFmpegExport: resolved ffmpeg.exe -> %s", WideToUtf8(g_resolvedFfmpegPath).c_str());
    return true;
}

bool IsFfmpegExportActive() {
    return g_ffmpegConfigured && g_exportHooksReady;
}

void SetExportProgressHooks(uintptr_t reportProgressAddr, uintptr_t cancelEventPtrAddr) {
    g_reportProgressAddr = reportProgressAddr;
    g_cancelEventPtrAddr = cancelEventPtrAddr;
    g_exportHooksReady = (reportProgressAddr != 0);
}

void SetCurrentExportProgressCtx(void* ctx) {
    t_exportProgressCtx = ctx;
}

int RunFfmpegMovieExport(
    const char* sourcePath,
    const char* destPath,
    int64_t markStart100ns,
    int64_t markEnd100ns,
    int rotation,
    float /*scale*/) {

    if (!sourcePath || !destPath || !sourcePath[0] || !destPath[0]) {
        LogPrintf("FFmpegExport: invalid source/dest path");
        return kExportResultError;
    }

    // Reload INI on every export so users can adjust settings without restarting Picasa.
    FfmpegExportConfig cfg = LoadExportConfig(g_activeIniPath);
    std::wstring ffmpegExe = ResolveFfmpegPath(cfg);
    if (ffmpegExe.empty()) {
        ffmpegExe = g_resolvedFfmpegPath;
    }
    if (ffmpegExe.empty() || !FileExistsW(ffmpegExe)) {
        LogPrintf("FFmpegExport: ffmpeg.exe missing during export");
        return kExportResultError;
    }

    std::wstring srcW = Utf8OrAnsiToWide(sourcePath);
    std::wstring dstW = Utf8OrAnsiToWide(destPath);
    int64_t startUs = (markStart100ns > 0) ? (markStart100ns / 10) : 0;
    int64_t endUs = (markEnd100ns > 0) ? (markEnd100ns / 10) : -1;
    int64_t knownDurationUs = (endUs > startUs) ? (endUs - startUs) : 0;

    std::string effectiveMode = cfg.mode;
    if (_stricmp(effectiveMode.c_str(), "copy") != 0 &&
        _stricmp(effectiveMode.c_str(), "h264") != 0 &&
        _stricmp(effectiveMode.c_str(), "hevc") != 0) {
        effectiveMode = "h264";
    }
    if (_stricmp(effectiveMode.c_str(), "copy") == 0 && rotation != 0) {
        LogPrintf("FFmpegExport: rotation=%d requires re-encoding; switching Mode=copy -> h264", rotation);
        effectiveMode = "h264";
    }

    ULONGLONG tStart = GetTickCount64();
    std::wstring cmdLine = BuildFfmpegCommandLine(
        ffmpegExe, cfg, effectiveMode, srcW, dstW, markStart100ns, markEnd100ns, rotation);

    LogPrintf("FFmpegExport: start mode=%s rot=%d trim=[%.3fs -> %s] src=\"%s\" dst=\"%s\"",
        effectiveMode.c_str(),
        rotation,
        static_cast<double>(startUs) / 1000000.0,
        (endUs > 0) ? (std::to_string(static_cast<double>(endUs) / 1000000.0) + "s").c_str() : "end",
        sourcePath,
        destPath);
    LogVerbosePrintf("FFmpegExport: cmd=%s", WideToUtf8(cmdLine).c_str());

    DWORD exitCode = 0;
    std::string stderrTail;
    int rc = ExecuteFfmpegOnce(cmdLine, dstW, knownDurationUs, t_exportProgressCtx, exitCode, stderrTail);

    // If stream-copy failed (e.g. WMA2/PCM audio or codec incompatible with MP4), retry once with h264.
    if (rc == kExportResultError && _stricmp(effectiveMode.c_str(), "copy") == 0) {
        LogPrintf("FFmpegExport: copy mode failed (exit=%lu), retrying with h264. cmd=%s\nstderr:\n%s",
            exitCode, WideToUtf8(cmdLine).c_str(), stderrTail.c_str());
        effectiveMode = "h264";
        cmdLine = BuildFfmpegCommandLine(
            ffmpegExe, cfg, effectiveMode, srcW, dstW, markStart100ns, markEnd100ns, rotation);
        LogVerbosePrintf("FFmpegExport: retry cmd=%s", WideToUtf8(cmdLine).c_str());
        rc = ExecuteFfmpegOnce(cmdLine, dstW, knownDurationUs, t_exportProgressCtx, exitCode, stderrTail);
    }

    if (rc == kExportResultCancelled) {
        return kExportResultCancelled;
    }

    if (rc != kExportResultOk) {
        LogPrintf("FFmpegExport: failed (exit=%lu). cmd=%s\nstderr tail:\n%s",
            exitCode, WideToUtf8(cmdLine).c_str(), stderrTail.c_str());
        DeleteFileW(dstW.c_str());
        return kExportResultError;
    }

    int64_t outSize = 0;
    if (!GetOutputFileSize(dstW, outSize) || outSize <= 0) {
        LogPrintf("FFmpegExport: output file missing or empty after exit 0: \"%s\"", destPath);
        DeleteFileW(dstW.c_str());
        return kExportResultError;
    }

    if (cfg.keepFileTimestamps) {
        CopyFileTimestamps(srcW, dstW);
    }

    CallPicasaReportProgress(g_reportProgressAddr, t_exportProgressCtx, nullptr, 1.0);
    double elapsedSec = static_cast<double>(GetTickCount64() - tStart) / 1000.0;
    LogPrintf("FFmpegExport: succeeded in %.2fs, output=%lld bytes", elapsedSec, static_cast<long long>(outSize));
    return kExportResultOk;
}
