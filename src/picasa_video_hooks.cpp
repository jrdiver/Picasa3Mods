#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <string>
#include "MinHook.h"
#include "picasa_video_hooks.h"
#include "picasa_raw_hook.h"
#include "ffmpeg_export.h"
#include "log.h"

namespace {
    // Verified RVAs for Picasa 3.9.141.259 (ImageBase = 0x00400000, ASLR = False)
    constexpr uintptr_t kRva_HasMp4DirectShow        = 0x0064CC00; // VA 0x00A4CC00
    constexpr uintptr_t kRva_RegisterExtension       = 0x000FA590; // VA 0x004FA590
    constexpr uintptr_t kRva_UnregisterExtension     = 0x000FA8B0; // VA 0x004FA8B0
    constexpr uintptr_t kRva_RegisterExtTable        = 0x00112D80; // VA 0x00512D80
    constexpr uintptr_t kRva_YtStringAppendCStr      = 0x00585AF0; // VA 0x00985AF0
    constexpr uintptr_t kRva_GetFileTypeFromFilename = 0x0064C140; // VA 0x00A4C140
    constexpr uintptr_t kRva_QueueMovie              = 0x00192DC0; // VA 0x00592DC0
    constexpr uintptr_t kRva_ExtTypeTable            = 0x00933418; // VA 0x00D33418 (.data)
    constexpr uintptr_t kRva_ExportEventCheckSkip    = 0x00067AEB; // VA 0x00467AEB (je 0x467aff -> jmp 0x467aff)
    constexpr uintptr_t kRva_EnumDrivesStartC        = 0x002DAC19; // VA 0x006DAC19 inside EnumDrivesByType (0x006DABF0)
    constexpr uintptr_t kRva_SaveWatchedFolders      = 0x000F5960; // VA 0x004F5960 (writes watchedfolders.txt)

    // FFmpeg movie export hook & patch targets
    constexpr uintptr_t kRva_ExportMovie             = 0x00067090; // VA 0x00467090 (__thiscall, ret 0xC)
    constexpr uintptr_t kRva_ExportQtBranch          = 0x000674BC; // VA 0x004674BC (cmp [esp+0x84], 9; jne 0x467554)
    constexpr uintptr_t kRva_QuickTimeExport         = 0x00155910; // VA 0x00555910 (__cdecl)
    constexpr uintptr_t kRva_ExportExtWmv            = 0x0006AB47; // VA 0x0046AB47 (mov [esp+0x94], ".wmv"; mov [esp+0x44], 11)
    constexpr uintptr_t kRva_StrDotMp4               = 0x00886660; // VA 0x00C86660 (".mp4\0" in .rdata)
    constexpr uintptr_t kRva_ReportProgress          = 0x00015610; // VA 0x00415610 (EAX=status, [ESP+4]=ctx, [ESP+8]=double, ret 0xC)
    constexpr uintptr_t kRva_CancelEventPtr          = 0x009689CC; // VA 0x00D689CC (HANDLE*)

    constexpr uint8_t kSig_HasMp4DirectShow[8]        = { 0x83, 0xEC, 0x24, 0x53, 0x55, 0x56, 0x57, 0x68 };
    constexpr uint8_t kSig_RegisterExtension[8]       = { 0x83, 0xEC, 0x08, 0x53, 0x8B, 0x5C, 0x24, 0x10 };
    constexpr uint8_t kSig_UnregisterExtension[8]     = { 0x83, 0xEC, 0x10, 0x8B, 0x00, 0x85, 0xC0, 0x53 };
    constexpr uint8_t kSig_RegisterExtTable[8]        = { 0x33, 0xC9, 0x39, 0x0D, 0xA8, 0xA2, 0xD4, 0x00 };
    constexpr uint8_t kSig_YtStringAppendCStr[8]      = { 0x51, 0x53, 0x8B, 0x5C, 0x24, 0x0C, 0x83, 0x3B };
    constexpr uint8_t kSig_GetFileTypeFromFilename[8] = { 0x85, 0xD2, 0x74, 0x69, 0x80, 0x3A, 0x00, 0x74 };
    constexpr uint8_t kSig_QueueMovie[8]              = { 0x53, 0x55, 0x8B, 0x6C, 0x24, 0x0C, 0x56, 0x57 };
    constexpr uint8_t kSig_ExportEventCheckSkip[8]    = { 0x74, 0x12, 0x8B, 0x54, 0x24, 0x3C, 0x3B, 0xD0 };
    constexpr uint8_t kSig_EnumDrivesStartC[18] = {
        0x89, 0x44, 0x24, 0x30,                         // mov [esp+0x30], eax
        0xB0, 0x43,                                     // mov al, 'C'
        0xC7, 0x44, 0x24, 0x28, 0x04, 0x00, 0x00, 0x00, // mov dword [esp+0x28], 4 (1<<2)
        0x88, 0x44, 0x24, 0x1B                          // mov [esp+0x1b], al
    };
    constexpr uint8_t kSig_SaveWatchedFolders[12]     = { 0x8B, 0x00, 0x83, 0xEC, 0x14, 0x85, 0xC0, 0x53, 0x8B, 0x5C, 0x24, 0x1C };
    constexpr uint8_t kSig_ExportMovie[8]             = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xC0, 0xB8, 0xF4 };
    constexpr uint8_t kSig_ExportQtBranch[14]         = { 0x83, 0xBC, 0x24, 0x84, 0x00, 0x00, 0x00, 0x09, 0x0F, 0x85, 0x8A, 0x00, 0x00, 0x00 };
    constexpr uint8_t kSig_QuickTimeExport[8]         = { 0x83, 0xEC, 0x34, 0x56, 0x33, 0xF6, 0x39, 0x35 };
    constexpr uint8_t kSig_ExportExtWmv[19]           = { 0xC7, 0x84, 0x24, 0x94, 0x00, 0x00, 0x00, 0x44, 0x1A, 0xC8, 0x00, 0xC7, 0x44, 0x24, 0x44, 0x0B, 0x00, 0x00, 0x00 };
    constexpr uint8_t kSig_StrDotMp4[5]               = { 0x2E, 0x6D, 0x70, 0x34, 0x00 };
    constexpr uint8_t kSig_ReportProgress[8]          = { 0x83, 0xEC, 0x08, 0x53, 0x8B, 0x5C, 0x24, 0x10 };

    struct ExtTypeEntry {
        const char* ext;
        int32_t fileType;
    };

    struct StaticYtString {
        uint32_t header; // low byte = refcount (>= 0x80 => immortal/static), upper 24 bits = length
        char text[16];
    };

    // Extra extensions registered under the DirectShow movie type alongside .mkv
    // Note: .mp4 is included here too for scanner safety even though Hook 1 enables it elsewhere.
    const StaticYtString kExtraStaticYtExts[] = {
        { 0xFFu | (4u << 8), ".mp4"  },
        { 0xFFu | (4u << 8), ".mov"  },
        { 0xFFu | (4u << 8), ".m4v"  },
        { 0xFFu | (4u << 8), ".3gp"  },
        { 0xFFu | (4u << 8), ".3g2"  },
        { 0xFFu | (4u << 8), ".m2v"  },
        { 0xFFu | (5u << 8), ".webm" },
        { 0xFFu | (5u << 8), ".m2ts" },
        { 0xFFu | (4u << 8), ".flv"  },
        { 0xFFu | (4u << 8), ".ogv"  },
        { 0xFFu | (4u << 8), ".ogg"  },
    };

    const char* const kExtraMovieExts[] = {
        ".mov", ".m4v", ".3gp", ".3g2", ".m2v",
        ".webm", ".m2ts", ".flv", ".ogv", ".ogg",
        nullptr
    };

    const char* const kProtectedUnregExts[] = {
        ".mov", ".mp4", ".m4v", ".3gp", ".3g2", ".m2v",
        ".webm", ".m2ts", ".flv", ".ogv", ".ogg",
        nullptr
    };

    const char* const kExtraRawExts[] = {
        ".ori", ".cr3", ".rwl", ".iiq", ".gpr", ".fff",
        nullptr
    };

    const StaticYtString kExtraStaticRawYtExts[] = {
        { 0xFFu | (4u << 8), ".ori" },
        { 0xFFu | (4u << 8), ".cr3" },
        { 0xFFu | (4u << 8), ".rwl" },
        { 0xFFu | (4u << 8), ".iiq" },
        { 0xFFu | (4u << 8), ".gpr" },
        { 0xFFu | (4u << 8), ".fff" },
    };

    const char* kFilterAppendExts = ";*.mov;*.m4v;*.3gp;*.3g2;*.m2v;*.webm;*.mts;*.m2ts;*.flv;*.ogv;*.ogg";

    bool VerifySignature(const char* name, uintptr_t addr, const uint8_t* sig, size_t len) {
        const auto* p = reinterpret_cast<const uint8_t*>(addr);
        if (std::memcmp(p, sig, len) == 0) {
            return true;
        }
        LogPrintf("ERROR: Signature mismatch for %s at 0x%08X (len=%u, first byte=0x%02X)",
            name, static_cast<unsigned>(addr), static_cast<unsigned>(len), p[0]);
        return false;
    }

    bool PatchCodeBytes(const char* name, uintptr_t addr, const void* data, size_t len) {
        auto* p = reinterpret_cast<uint8_t*>(addr);
        DWORD oldProt = 0;
        if (!VirtualProtect(p, len, PAGE_EXECUTE_READWRITE, &oldProt)) {
            LogPrintf("ERROR: VirtualProtect failed for %s @ 0x%08X (err=%lu)",
                name, static_cast<unsigned>(addr), GetLastError());
            return false;
        }
        std::memcpy(p, data, len);
        FlushInstructionCache(GetCurrentProcess(), p, len);
        DWORD tmp = 0;
        VirtualProtect(p, len, oldProt, &tmp);
        return true;
    }

    // Hook 1: HasMp4DirectShow (0x00A4CC00, __cdecl, 0 args, returns bool)
    using FnHasMp4DirectShow = bool (__cdecl*)();
    FnHasMp4DirectShow g_origHasMp4DirectShow = nullptr;

    bool __cdecl Hook_HasMp4DirectShow() {
        static bool s_logged = false;
        if (!s_logged) {
            s_logged = true;
            LogVerbosePrintf("HasMp4DirectShow() -> forced true");
        }
        return true;
    }

    // Hook 2: RegisterExtension (0x004FA590, __stdcall, 3 args, ret 0xC)
    using FnRegisterExtension = void (__stdcall*)(void* scannerObj, void** ytStrPtr, int fileType);
    FnRegisterExtension g_origRegisterExtension = nullptr;
    __declspec(thread) bool t_inRegisterExt = false;

    void __stdcall Hook_RegisterExtension(void* scannerObj, void** ytStrPtr, int fileType) {
        g_origRegisterExtension(scannerObj, ytStrPtr, fileType);

        if (t_inRegisterExt || !ytStrPtr || !*ytStrPtr) {
            return;
        }

        const char* cstr = reinterpret_cast<const char*>(*ytStrPtr) + 4;
        if (_stricmp(cstr, ".mkv") == 0) {
            t_inRegisterExt = true;
            LogVerbosePrintf("RegisterExtension(.mkv, fileType=%d) -> registering extra DirectShow movie extensions", fileType);
            for (const auto& ext : kExtraStaticYtExts) {
                void* ptr = const_cast<StaticYtString*>(&ext);
                g_origRegisterExtension(scannerObj, &ptr, fileType);
            }
            t_inRegisterExt = false;
        } else if (IsLibRawActive() && _stricmp(cstr, ".orf") == 0) {
            t_inRegisterExt = true;
            LogVerbosePrintf("RegisterExtension(.orf, fileType=%d) -> registering extra LibRaw extensions", fileType);
            for (const auto& ext : kExtraStaticRawYtExts) {
                void* ptr = const_cast<StaticYtString*>(&ext);
                g_origRegisterExtension(scannerObj, &ptr, fileType);
            }
            t_inRegisterExt = false;
        }
    }

    // Hook 3: UnregisterExtension (0x004FA8B0, custom WPO: EAX = ytStrPtr, [ESP+4] = scannerObj, ret 4)
    void* g_origUnregisterExt = nullptr;

    bool __stdcall ShouldBlockUnregisterExt(void** ytStrPtr) {
        if (!ytStrPtr || !*ytStrPtr) return false;
        const char* cstr = reinterpret_cast<const char*>(*ytStrPtr) + 4;
        for (size_t i = 0; kProtectedUnregExts[i] != nullptr; ++i) {
            if (_stricmp(cstr, kProtectedUnregExts[i]) == 0) {
                LogVerbosePrintf("UnregisterExtension(%s) -> BLOCKED", cstr);
                return true;
            }
        }
        return false;
    }

    __declspec(naked) void Hook_UnregisterExtension() {
        __asm {
            push eax
            push ecx
            push edx
            push eax
            call ShouldBlockUnregisterExt
            test al, al
            pop edx
            pop ecx
            pop eax
            jnz block_it
            jmp dword ptr [g_origUnregisterExt]
        block_it:
            ret 4
        }
    }

    // Hook 4: RegisterExtTable (0x00512D80, custom WPO: EAX = const char**, 0 stack args, ret)
    void* g_origRegisterExtTable = nullptr;

    const char* const* __stdcall GetExtraExtTable(const char* const* tbl) {
        if (!tbl || !tbl[0]) return nullptr;
        if (_stricmp(tbl[0], ".avi") == 0) {
            LogVerbosePrintf("RegisterExtTable(.avi...) -> appending extra DirectShow movie extensions");
            return kExtraMovieExts;
        }
        if (IsLibRawActive() && _stricmp(tbl[0], ".raw") == 0) {
            LogVerbosePrintf("RegisterExtTable(.raw...) -> appending extra LibRaw extensions");
            return kExtraRawExts;
        }
        return nullptr;
    }

    __declspec(naked) void Hook_RegisterExtTable() {
        __asm {
            push ebx
            push ecx
            push edx
            mov ebx, eax
            call dword ptr [g_origRegisterExtTable]
            push ebx
            call GetExtraExtTable
            test eax, eax
            jz done
            call dword ptr [g_origRegisterExtTable]
        done:
            pop edx
            pop ecx
            pop ebx
            ret
        }
    }

    // Hook 5: ytString_AppendCStr (0x00985AF0, __stdcall, 2 args, ret 8)
    using FnYtStringAppendCStr = int (__stdcall*)(void** ytStrPtr, const char* cstr);
    FnYtStringAppendCStr g_origYtStringAppendCStr = nullptr;
    __declspec(thread) bool t_inAppendCStr = false;

    int __stdcall Hook_YtStringAppendCStr(void** ytStrPtr, const char* cstr) {
        // Prevent foo.mp4 -> foo.mp4.mp4 when FFmpeg export forces the ".mp4" suffix.
        if (IsFfmpegExportActive() && cstr && _stricmp(cstr, ".mp4") == 0 && ytStrPtr && *ytStrPtr) {
            const char* existing = reinterpret_cast<const char*>(*ytStrPtr) + 4;
            size_t len = std::strlen(existing);
            if (len >= 4 && _stricmp(existing + len - 4, ".mp4") == 0) {
                return 0;
            }
        }
        int r = g_origYtStringAppendCStr(ytStrPtr, cstr);
        if (!t_inAppendCStr && cstr &&
            std::strncmp(cstr, "*.avi;*.mpg;*.mpeg;*.wmv", 24) == 0) {
            t_inAppendCStr = true;
            LogVerbosePrintf("ytString_AppendCStr(movie filter) -> appending extra video extensions");
            g_origYtStringAppendCStr(ytStrPtr, kFilterAppendExts);
            t_inAppendCStr = false;
        }
        return r;
    }

    // Hook 6: GetFileTypeFromFilename (0x00A4C140, custom WPO: EDX = const char* path, ret int in EAX)
    void* g_origGetFileTypeFromFilename = nullptr;

    int __stdcall RemapFileTypeResult(const char* path, int origType) {
        if (origType == 9) {
            return 10; // Remap QuickTime movie type (9) -> DirectShow movie type (10)
        }
        if (origType <= 0 && path && path[0]) {
            const char* dot = std::strrchr(path, '.');
            if (dot) {
                static const char* const kExtraDirectShowExts[] = {
                    ".webm", ".flv", ".m4v", ".mov", ".mp4", ".3gp", ".3g2", ".m2ts", ".mts"
                };
                for (const char* ext : kExtraDirectShowExts) {
                    if (_stricmp(dot, ext) == 0) {
                        return 10;
                    }
                }
                if (IsLibRawActive()) {
                    for (size_t i = 0; kExtraRawExts[i] != nullptr; ++i) {
                        if (_stricmp(dot, kExtraRawExts[i]) == 0) {
                            return 18; // RAW image type
                        }
                    }
                }
            }
        }
        return origType;
    }

    __declspec(naked) void Hook_GetFileTypeFromFilename() {
        __asm {
            push ebx
            push ecx
            push edx
            mov ebx, edx
            call dword ptr [g_origGetFileTypeFromFilename]
            push eax
            push ebx
            call RemapFileTypeResult
            pop edx
            pop ecx
            pop ebx
            ret
        }
    }

    // Hook 7: ytMoviePlayThread::QueueMovie (0x00592DC0, custom WPO: EAX = this,
    // [ESP+4] = ytString* filePath, [ESP+8] = movieObj, [ESP+0xC] = bool isQuickTime,
    // [ESP+0x10] = arg4, [ESP+0x14] = notify, ret 0x14)
    void* g_origQueueMovie = nullptr;

    void __stdcall LogAndForceDirectShowQueue(void** ytPathPtr, uint32_t* pIsQuickTime) {
        const char* path = "(null)";
        if (ytPathPtr && *ytPathPtr) {
            path = reinterpret_cast<const char*>(*ytPathPtr) + 4;
        }
        uint32_t origQt = pIsQuickTime ? *pIsQuickTime : 0;
        if (origQt != 0) {
            LogVerbosePrintf("QueueMovie(\"%s\", isQuickTime=%u) -> forcing isQuickTime=0 (DirectShow)",
                path, static_cast<unsigned>(origQt));
            *pIsQuickTime = 0;
        } else {
            LogVerbosePrintf("QueueMovie(\"%s\", isQuickTime=0)", path);
        }
    }

    __declspec(naked) void Hook_QueueMovie() {
        __asm {
            push eax
            push ecx
            push edx
            lea ecx, [esp + 0x18]
            push ecx
            push dword ptr [esp + 0x14]
            call LogAndForceDirectShowQueue
            pop edx
            pop ecx
            pop eax
            jmp dword ptr [g_origQueueMovie]
        }
    }

    // Hook 8: ExportMovie (0x00467090, __thiscall: ECX=this, 3 stack args, ret 0xC)
    using FnExportMovie = int (__fastcall*)(void* self, void* unusedEdx, int itemIdx, void** destPathYtStr, void* progressCtx);
    FnExportMovie g_origExportMovie = nullptr;

    int __fastcall Hook_ExportMovie(void* self, void* unusedEdx, int itemIdx, void** destPathYtStr, void* progressCtx) {
        SetCurrentExportProgressCtx(progressCtx);
        int result = g_origExportMovie(self, unusedEdx, itemIdx, destPathYtStr, progressCtx);
        SetCurrentExportProgressCtx(nullptr);
        return result;
    }

    // Hook 9: QuickTimeExportMovie (0x00555910, __cdecl)
    using FnQuickTimeExportMovie = int (__cdecl*)(
        const char* sourcePath,
        const char* destPath,
        int64_t markStart100ns,
        int64_t markEnd100ns,
        int rotation,
        float scale);
    FnQuickTimeExportMovie g_origQuickTimeExport = nullptr;

    int __cdecl Hook_QuickTimeExportMovie(
        const char* sourcePath,
        const char* destPath,
        int64_t markStart100ns,
        int64_t markEnd100ns,
        int rotation,
        float scale) {
        return RunFfmpegMovieExport(sourcePath, destPath, markStart100ns, markEnd100ns, rotation, scale);
    }

    // Hook 10: SaveWatchedFolders (0x004F5960, custom WPO: EAX = ytString** dirPathPtr,
    // [ESP+4] = const void* folderMgr, ret 4, returns 0).
    // Picasa opens watchedfolders.txt with plain "w" (truncate-in-place), so a crash or
    // power loss mid-save can truncate it and flip watched roots back to Scan Once.
    void* g_origSaveWatchedFolders = nullptr;

    std::wstring MultiByteToWidePath(const char* src) {
        if (!src || !src[0]) return std::wstring();
        int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, src, -1, nullptr, 0);
        UINT cp = CP_UTF8;
        DWORD flags = MB_ERR_INVALID_CHARS;
        if (len <= 0) {
            cp = CP_ACP;
            flags = 0;
            len = MultiByteToWideChar(cp, flags, src, -1, nullptr, 0);
        }
        if (len <= 1) return std::wstring();
        std::wstring out(static_cast<size_t>(len - 1), L'\0');
        if (MultiByteToWideChar(cp, flags, src, -1, &out[0], len) <= 0) {
            return std::wstring();
        }
        return out;
    }

    bool __stdcall TryAtomicSaveWatchedFolders(void** dirPathPtr, const void* folderMgr) {
        if (!dirPathPtr || !*dirPathPtr || !folderMgr) {
            return false;
        }
        uint32_t dirHdr = 0;
        std::memcpy(&dirHdr, *dirPathPtr, sizeof(dirHdr));
        if ((dirHdr & 0xFFFFFF00u) == 0) {
            return false;
        }
        const char* dirCStr = reinterpret_cast<const char*>(*dirPathPtr) + 4;
        if (!dirCStr[0]) {
            return false;
        }

        std::wstring dir = MultiByteToWidePath(dirCStr);
        if (dir.empty()) {
            return false;
        }
        while (dir.size() > 1 && (dir.back() == L'\\' || dir.back() == L'/')) {
            if (dir.size() == 3 && dir[1] == L':') {
                break; // preserve drive root "C:\"
            }
            dir.pop_back();
        }

        const DWORD attrs = GetFileAttributesW(dir.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            return false;
        }

        const auto* mgrBytes = reinterpret_cast<const uint8_t*>(folderMgr);
        const uint8_t* const* items = nullptr;
        uint32_t rawCount = 0;
        std::memcpy(&items, mgrBytes + 0x364, sizeof(items));
        std::memcpy(&rawCount, mgrBytes + 0x368, sizeof(rawCount));
        const uint32_t count = rawCount >> 1;
        if (count > 0 && !items) {
            return false;
        }
        if (count > 100000u) {
            return false;
        }

        std::string content;
        content.reserve(static_cast<size_t>(count) * 48u);
        uint32_t writtenEntries = 0;
        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t* s = items[i];
            if (!s) continue;
            uint32_t hdr = 0;
            std::memcpy(&hdr, s, sizeof(hdr));
            if ((hdr & 0xFFFFFF00u) == 0) continue;
            const char* entry = reinterpret_cast<const char*>(s + 4);
            if (!entry[0]) continue;
            content.append(entry);
            content.append("\r\n", 2);
            ++writtenEntries;
        }

        std::wstring targetPath = dir;
        if (targetPath.back() != L'\\' && targetPath.back() != L'/') {
            targetPath.push_back(L'\\');
        }
        const std::wstring tmpPath = targetPath + L"watchedfolders.txt.tmp";
        targetPath += L"watchedfolders.txt";

        HANDLE hFile = CreateFileW(
            tmpPath.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (hFile == INVALID_HANDLE_VALUE) {
            LogPrintf("ERROR: Atomic SaveWatchedFolders CreateFileW failed (err=%lu), falling back", GetLastError());
            return false;
        }

        bool writeOk = true;
        size_t offset = 0;
        while (offset < content.size()) {
            const size_t remaining = content.size() - offset;
            const DWORD chunk = static_cast<DWORD>(remaining > 0x100000u ? 0x100000u : remaining);
            DWORD bytesWritten = 0;
            if (!WriteFile(hFile, content.data() + offset, chunk, &bytesWritten, nullptr) || bytesWritten != chunk) {
                writeOk = false;
                break;
            }
            offset += bytesWritten;
        }

        if (writeOk && !FlushFileBuffers(hFile)) {
            writeOk = false;
        }
        const DWORD writeErr = writeOk ? 0 : GetLastError();
        CloseHandle(hFile);

        if (!writeOk) {
            DeleteFileW(tmpPath.c_str());
            LogPrintf("ERROR: Atomic SaveWatchedFolders write/flush failed (err=%lu), falling back", writeErr);
            return false;
        }

        if (!MoveFileExW(tmpPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            const DWORD moveErr = GetLastError();
            DeleteFileW(tmpPath.c_str());
            LogPrintf("ERROR: Atomic SaveWatchedFolders MoveFileExW failed (err=%lu), falling back", moveErr);
            return false;
        }

        LogVerbosePrintf("SaveWatchedFolders -> atomic write ok (%u entries, %u bytes)",
            static_cast<unsigned>(writtenEntries),
            static_cast<unsigned>(content.size()));
        return true;
    }

    __declspec(naked) void Hook_SaveWatchedFolders() {
        __asm {
            push ecx
            push edx
            push eax
            push dword ptr [esp + 0x10]
            push eax
            call TryAtomicSaveWatchedFolders
            test al, al
            jz fallback
            add esp, 4
            pop edx
            pop ecx
            xor eax, eax
            ret 4
        fallback:
            pop eax
            pop edx
            pop ecx
            jmp dword ptr [g_origSaveWatchedFolders]
        }
    }

    void PatchStaticExtTypeTable(uintptr_t base) {
        auto* tbl = reinterpret_cast<ExtTypeEntry*>(base + kRva_ExtTypeTable);
        DWORD oldProt = 0;
        bool changedProt = false;
        if (VirtualProtect(tbl, sizeof(ExtTypeEntry) * 80, PAGE_READWRITE, &oldProt)) {
            changedProt = true;
        }
        int remapped = 0;
        for (int i = 0; i < 80; ++i) {
            if (!tbl[i].ext) break;
            if (tbl[i].fileType == 9) {
                LogVerbosePrintf("Patched ext table[%d] \"%s\": fileType 9 (QuickTime) -> 10 (DirectShow)",
                    i, tbl[i].ext);
                tbl[i].fileType = 10;
                ++remapped;
            }
        }
        if (changedProt) {
            DWORD tmp = 0;
            VirtualProtect(tbl, sizeof(ExtTypeEntry) * 80, oldProt, &tmp);
        }
        LogVerbosePrintf("Static extension table patch complete (%d entries remapped 9 -> 10)", remapped);
    }
} // namespace

bool InstallPicasaVideoHooks() {
    uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    LogVerbosePrintf("Picasa3.exe base = 0x%08X", static_cast<unsigned>(base));

    uintptr_t addrHasMp4  = base + kRva_HasMp4DirectShow;
    uintptr_t addrRegExt  = base + kRva_RegisterExtension;
    uintptr_t addrUnreg   = base + kRva_UnregisterExtension;
    uintptr_t addrRegTbl  = base + kRva_RegisterExtTable;
    uintptr_t addrAppend  = base + kRva_YtStringAppendCStr;
    uintptr_t addrGetType = base + kRva_GetFileTypeFromFilename;
    uintptr_t addrQueue   = base + kRva_QueueMovie;

    bool sigOk = true;
    sigOk &= VerifySignature("HasMp4DirectShow",        addrHasMp4,  kSig_HasMp4DirectShow,        sizeof(kSig_HasMp4DirectShow));
    sigOk &= VerifySignature("RegisterExtension",       addrRegExt,  kSig_RegisterExtension,       sizeof(kSig_RegisterExtension));
    sigOk &= VerifySignature("UnregisterExtension",     addrUnreg,   kSig_UnregisterExtension,     sizeof(kSig_UnregisterExtension));
    sigOk &= VerifySignature("RegisterExtTable",        addrRegTbl,  kSig_RegisterExtTable,        sizeof(kSig_RegisterExtTable));
    sigOk &= VerifySignature("ytString_AppendCStr",     addrAppend,  kSig_YtStringAppendCStr,      sizeof(kSig_YtStringAppendCStr));
    sigOk &= VerifySignature("GetFileTypeFromFilename", addrGetType, kSig_GetFileTypeFromFilename, sizeof(kSig_GetFileTypeFromFilename));
    sigOk &= VerifySignature("QueueMovie",              addrQueue,   kSig_QueueMovie,              sizeof(kSig_QueueMovie));

    if (!sigOk) {
        LogPrintf("Aborting Picasa internal RVA hooks due to signature mismatch (unsupported Picasa version?)");
        return false;
    }

    PatchStaticExtTypeTable(base);

    // Fix Picasa bug where trimmed-movie export stops polling CheckMediaEvents/EC_COMPLETE
    // once curPos >= markEnd, hanging forever in a 100ms WaitForSingleObject loop.
    uintptr_t addrExpSkip = base + kRva_ExportEventCheckSkip;
    if (VerifySignature("ExportEventCheckSkip", addrExpSkip, kSig_ExportEventCheckSkip, sizeof(kSig_ExportEventCheckSkip))) {
        const uint8_t jmpByte = 0xEB; // je +0x12 -> jmp +0x12 (always poll CheckMediaEvents)
        if (PatchCodeBytes("ExportEventCheckSkip", addrExpSkip, &jmpByte, 1)) {
            LogVerbosePrintf("Patched export event-check skip @ 0x%08X (74 12 -> EB 12)",
                static_cast<unsigned>(addrExpSkip));
        }
    }

    // Allow A: and B: drives in Folder Manager / Add Folder to Picasa:
    // Picasa's EnumDrivesByType (0x006DABF0) hardcodes starting its GetLogicalDrives() loop
    // at 'C' (bit 2). Starting at 'A' (bit 0) lets HDDs/network/subst drives on A:/B: appear
    // while skipping unmapped bits immediately.
    uintptr_t addrEnumDrives = base + kRva_EnumDrivesStartC;
    if (VerifySignature("EnumDrivesStartC", addrEnumDrives, kSig_EnumDrivesStartC, sizeof(kSig_EnumDrivesStartC))) {
        static const uint8_t kPatchAllowAB[10] = {
            0xB0, 0x41,                                     // mov al, 'A'
            0xC7, 0x44, 0x24, 0x28, 0x01, 0x00, 0x00, 0x00  // mov dword [esp+0x28], 1 (1<<0)
        };
        if (PatchCodeBytes("EnumDrivesAllowAB", addrEnumDrives + 4, kPatchAllowAB, sizeof(kPatchAllowAB))) {
            LogVerbosePrintf("Patched EnumDrivesByType @ 0x%08X to start at A: (allow A:/B: drives)",
                static_cast<unsigned>(addrEnumDrives + 4));
        }
    }

    auto createHook = [](const char* name, uintptr_t target, void* detour, void** orig) -> bool {
        MH_STATUS st = MH_CreateHook(reinterpret_cast<LPVOID>(target), detour, orig);
        if (st != MH_OK) {
            LogPrintf("ERROR: MH_CreateHook(%s @ 0x%08X) failed: %s",
                name, static_cast<unsigned>(target), MH_StatusToString(st));
            return false;
        }
        LogVerbosePrintf("Hooked %s @ 0x%08X", name, static_cast<unsigned>(target));
        return true;
    };

    bool ok = true;
    ok &= createHook("HasMp4DirectShow",        addrHasMp4,  reinterpret_cast<void*>(&Hook_HasMp4DirectShow),    reinterpret_cast<void**>(&g_origHasMp4DirectShow));
    ok &= createHook("RegisterExtension",       addrRegExt,  reinterpret_cast<void*>(&Hook_RegisterExtension),   reinterpret_cast<void**>(&g_origRegisterExtension));
    ok &= createHook("UnregisterExtension",     addrUnreg,   reinterpret_cast<void*>(&Hook_UnregisterExtension), &g_origUnregisterExt);
    ok &= createHook("RegisterExtTable",        addrRegTbl,  reinterpret_cast<void*>(&Hook_RegisterExtTable),    &g_origRegisterExtTable);
    ok &= createHook("ytString_AppendCStr",     addrAppend,  reinterpret_cast<void*>(&Hook_YtStringAppendCStr),  reinterpret_cast<void**>(&g_origYtStringAppendCStr));
    ok &= createHook("GetFileTypeFromFilename", addrGetType, reinterpret_cast<void*>(&Hook_GetFileTypeFromFilename), &g_origGetFileTypeFromFilename);
    ok &= createHook("QueueMovie",              addrQueue,   reinterpret_cast<void*>(&Hook_QueueMovie),          &g_origQueueMovie);

    // Atomic watchedfolders.txt writes so crashes mid-save cannot truncate watched roots to Scan Once.
    uintptr_t addrSaveWatched = base + kRva_SaveWatchedFolders;
    if (VerifySignature("SaveWatchedFolders", addrSaveWatched, kSig_SaveWatchedFolders, sizeof(kSig_SaveWatchedFolders))) {
        createHook("SaveWatchedFolders", addrSaveWatched, reinterpret_cast<void*>(&Hook_SaveWatchedFolders), &g_origSaveWatchedFolders);
    }

    // Optional FFmpeg movie export upgrade (falls back cleanly to WMV if ffmpeg.exe is missing or Engine=wmv)
    if (InitFfmpegExport()) {
        uintptr_t addrExportMovie   = base + kRva_ExportMovie;
        uintptr_t addrQtBranch      = base + kRva_ExportQtBranch;
        uintptr_t addrQtExport      = base + kRva_QuickTimeExport;
        uintptr_t addrExportExtWmv  = base + kRva_ExportExtWmv;
        uintptr_t addrStrDotMp4     = base + kRva_StrDotMp4;
        uintptr_t addrReportProg    = base + kRva_ReportProgress;
        uintptr_t addrCancelEvtPtr  = base + kRva_CancelEventPtr;

        bool ffSigOk = true;
        ffSigOk &= VerifySignature("ExportMovie",        addrExportMovie,  kSig_ExportMovie,     sizeof(kSig_ExportMovie));
        ffSigOk &= VerifySignature("ExportQtBranch",     addrQtBranch,     kSig_ExportQtBranch,  sizeof(kSig_ExportQtBranch));
        ffSigOk &= VerifySignature("QuickTimeExport",    addrQtExport,     kSig_QuickTimeExport, sizeof(kSig_QuickTimeExport));
        ffSigOk &= VerifySignature("ExportExtWmv",       addrExportExtWmv, kSig_ExportExtWmv,    sizeof(kSig_ExportExtWmv));
        ffSigOk &= VerifySignature("StrDotMp4",          addrStrDotMp4,    kSig_StrDotMp4,       sizeof(kSig_StrDotMp4));
        ffSigOk &= VerifySignature("ReportProgress",     addrReportProg,   kSig_ReportProgress,  sizeof(kSig_ReportProgress));

        if (ffSigOk) {
            static const uint8_t kNops6[6] = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
            const uint32_t mp4Ptr = static_cast<uint32_t>(addrStrDotMp4);
            const uint32_t fakeFileType = 0x7FFFFFFFu;

            bool patched = true;
            patched &= PatchCodeBytes("ExportQtBranch", addrQtBranch + 8, kNops6, sizeof(kNops6));
            patched &= PatchCodeBytes("ExportExtMp4Ptr", addrExportExtWmv + 7, &mp4Ptr, sizeof(mp4Ptr));
            patched &= PatchCodeBytes("ExportExtMp4Type", addrExportExtWmv + 15, &fakeFileType, sizeof(fakeFileType));

            bool hooked = false;
            if (patched) {
                hooked = createHook("ExportMovie", addrExportMovie,
                    reinterpret_cast<void*>(&Hook_ExportMovie),
                    reinterpret_cast<void**>(&g_origExportMovie));
                hooked &= createHook("QuickTimeExportMovie", addrQtExport,
                    reinterpret_cast<void*>(&Hook_QuickTimeExportMovie),
                    reinterpret_cast<void**>(&g_origQuickTimeExport));
            }
            if (patched && hooked) {
                SetExportProgressHooks(addrReportProg, addrCancelEvtPtr);
                LogVerbosePrintf("FFmpeg movie export hooks enabled (.mp4 output, live progress/cancel)");
            } else {
                LogPrintf("ERROR: Failed to enable FFmpeg movie export hooks; falling back to WMV");
            }
        } else {
            LogPrintf("ERROR: FFmpeg export signature mismatch; leaving Picasa WMV fallback active");
        }
    }

    const bool rawOk = InstallPicasaRawHook(base);

    LogPrintf("Picasa hooks ready (video=%s, export=%s, raw=%s)",
        ok ? "ok" : "partial",
        IsFfmpegExportActive() ? "ffmpeg-mp4" : "legacy-wmv",
        rawOk ? "libraw" : "legacy-dcraw");
    return ok;
}
