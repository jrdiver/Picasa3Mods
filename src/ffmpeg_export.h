#pragma once

#include <cstdint>
#include <string>

struct FfmpegExportConfig {
    std::string engine = "ffmpeg";       // "ffmpeg" or "wmv"
    std::wstring ffmpegPath;             // Optional explicit path to ffmpeg.exe
    std::string mode = "h264";           // "h264" | "hevc" | "copy"
    int crf = 18;                        // Quality (lower = better, 18-23 typical)
    std::string preset = "medium";       // x264/x265 preset
    std::string audioBitrate = "192k";   // e.g. "192k", or "copy"
    bool squarePixels = true;            // Bake non-square SAR (e.g. anamorphic DVD) into square pixels
    int maxHeight = 0;                   // 0 = keep original height
    bool keepFileTimestamps = true;      // Preserve source Creation/Write FILETIME
    std::wstring extraArgs;              // Optional extra FFmpeg output args
};

bool InitFfmpegExport();
bool IsFfmpegExportActive();
std::wstring GetFfmpegResolvedPath();
std::wstring GetActiveIniPath();
void SetExportProgressHooks(uintptr_t reportProgressAddr, uintptr_t cancelEventPtrAddr);
void SetCurrentExportProgressCtx(void* ctx);
int RunFfmpegMovieExport(
    const char* sourcePath,
    const char* destPath,
    int64_t markStart100ns,
    int64_t markEnd100ns,
    int rotation,
    float scale);
