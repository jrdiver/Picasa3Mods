#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include "log.h"
#include "mod_version.h"

namespace {
    CRITICAL_SECTION g_logCs;
    bool g_logCsInit = false;
    bool g_verboseLog = false;
    HANDLE g_logFile = INVALID_HANDLE_VALUE;

    bool FileExistsSimple(const wchar_t* path) {
        if (!path || !path[0]) return false;
        DWORD attr = GetFileAttributesW(path);
        return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
    }

    bool ReadVerboseSettingFromIni() {
        wchar_t localAppData[MAX_PATH] = {};
        DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
        if (len > 0 && len < MAX_PATH - 48) {
            wchar_t primary[MAX_PATH] = {};
            swprintf_s(primary, L"%s\\PicasaMod\\PicasaMod.ini", localAppData);
            if (FileExistsSimple(primary)) {
                return GetPrivateProfileIntW(L"General", L"VerboseLog", 0, primary) != 0;
            }
        }

        wchar_t exePath[MAX_PATH] = {};
        DWORD elen = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        if (elen > 0 && elen < MAX_PATH) {
            wchar_t* slash = wcsrchr(exePath, L'\\');
            if (slash) {
                slash[1] = L'\0';
                wchar_t fallback[MAX_PATH] = {};
                swprintf_s(fallback, L"%sPicasaMod.ini", exePath);
                if (FileExistsSimple(fallback)) {
                    return GetPrivateProfileIntW(L"General", L"VerboseLog", 0, fallback) != 0;
                }
            }
        }
        return false;
    }

    void WriteFormattedLine(const char* body) {
        char ts[64] = {};
        SYSTEMTIME st = {};
        GetLocalTime(&st);
        std::snprintf(ts, sizeof(ts), "[%02u:%02u:%02u.%03u][T%lu] ",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
            static_cast<unsigned long>(GetCurrentThreadId()));

        char line[1152] = {};
        int n = std::snprintf(line, sizeof(line), "%s%s\r\n", ts, body);
        if (n <= 0) return;
        if (static_cast<size_t>(n) >= sizeof(line)) n = static_cast<int>(sizeof(line) - 1);

        EnterCriticalSection(&g_logCs);
        OutputDebugStringA(line);
        if (g_logFile != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(g_logFile, line, static_cast<DWORD>(n), &written, nullptr);
        }
        LeaveCriticalSection(&g_logCs);
    }
} // namespace

void LogInit(const wchar_t* exeName) {
    if (!g_logCsInit) {
        InitializeCriticalSection(&g_logCs);
        g_logCsInit = true;
    }

    wchar_t tempDir[MAX_PATH] = {};
    DWORD tlen = GetTempPathW(MAX_PATH, tempDir);
    if (tlen == 0 || tlen >= MAX_PATH - 64) {
        return;
    }

    // Strip extension from exeName for cleaner filename
    wchar_t base[64] = {};
    if (exeName && exeName[0]) {
        wcsncpy_s(base, exeName, _TRUNCATE);
        wchar_t* dot = wcsrchr(base, L'.');
        if (dot) *dot = L'\0';
    } else {
        wcscpy_s(base, L"unknown");
    }

    wchar_t logPath[MAX_PATH] = {};
    swprintf_s(logPath, L"%sPicasaMod_%s_%lu.log",
        tempDir, base, static_cast<unsigned long>(GetCurrentProcessId()));

    EnterCriticalSection(&g_logCs);
    if (g_logFile == INVALID_HANDLE_VALUE) {
        g_logFile = CreateFileW(
            logPath,
            GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
    }
    LeaveCriticalSection(&g_logCs);

    g_verboseLog = ReadVerboseSettingFromIni();

    LogPrintf(PICASAMOD_NAME_A " v" PICASAMOD_VERSION_A " initialized (PID=%lu, verbose=%d)",
        static_cast<unsigned long>(GetCurrentProcessId()),
        g_verboseLog ? 1 : 0);
}

void LogInitAppend(const wchar_t* tag, unsigned long sessionId) {
    if (!g_logCsInit) {
        InitializeCriticalSection(&g_logCs);
        g_logCsInit = true;
    }

    wchar_t tempDir[MAX_PATH] = {};
    DWORD tlen = GetTempPathW(MAX_PATH, tempDir);
    if (tlen == 0 || tlen >= MAX_PATH - 64) {
        return;
    }

    wchar_t base[64] = {};
    if (tag && tag[0]) {
        wcsncpy_s(base, tag, _TRUNCATE);
        wchar_t* dot = wcsrchr(base, L'.');
        if (dot) *dot = L'\0';
    } else {
        wcscpy_s(base, L"helper");
    }

    wchar_t logPath[MAX_PATH] = {};
    swprintf_s(logPath, L"%sPicasaMod_%s_%lu.log", tempDir, base, sessionId);

    EnterCriticalSection(&g_logCs);
    if (g_logFile == INVALID_HANDLE_VALUE) {
        g_logFile = CreateFileW(
            logPath,
            GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (g_logFile != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER zero = {};
            SetFilePointerEx(g_logFile, zero, nullptr, FILE_END);
        }
    }
    LeaveCriticalSection(&g_logCs);

    g_verboseLog = ReadVerboseSettingFromIni();

    LogPrintf("LogInitAppend attached (PID=%lu, session=%lu, verbose=%d)",
        static_cast<unsigned long>(GetCurrentProcessId()),
        sessionId,
        g_verboseLog ? 1 : 0);
}

void LogShutdown() {
    if (!g_logCsInit) return;
    EnterCriticalSection(&g_logCs);
    if (g_logFile != INVALID_HANDLE_VALUE) {
        CloseHandle(g_logFile);
        g_logFile = INVALID_HANDLE_VALUE;
    }
    LeaveCriticalSection(&g_logCs);
    DeleteCriticalSection(&g_logCs);
    g_logCsInit = false;
}

bool LogIsVerbose() {
    return g_verboseLog;
}

void LogSetVerbose(bool verbose) {
    g_verboseLog = verbose;
}

void LogPrintf(const char* fmt, ...) {
    if (!g_logCsInit || !fmt) return;
    char body[1024] = {};
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);
    WriteFormattedLine(body);
}

void LogPrintfW(const wchar_t* fmt, ...) {
    if (!g_logCsInit || !fmt) return;
    wchar_t wbody[1024] = {};
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(wbody, _TRUNCATE, fmt, ap);
    va_end(ap);

    char utf8[1536] = {};
    int conv = WideCharToMultiByte(CP_UTF8, 0, wbody, -1, utf8, static_cast<int>(sizeof(utf8) - 1), nullptr, nullptr);
    if (conv <= 0) {
        LogPrintf("<WideCharToMultiByte failed>");
        return;
    }
    WriteFormattedLine(utf8);
}

void LogVerbosePrintf(const char* fmt, ...) {
    if (!g_verboseLog || !g_logCsInit || !fmt) return;
    char body[1024] = {};
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);
    WriteFormattedLine(body);
}

void LogVerbosePrintfW(const wchar_t* fmt, ...) {
    if (!g_verboseLog || !g_logCsInit || !fmt) return;
    wchar_t wbody[1024] = {};
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(wbody, _TRUNCATE, fmt, ap);
    va_end(ap);

    char utf8[1536] = {};
    int conv = WideCharToMultiByte(CP_UTF8, 0, wbody, -1, utf8, static_cast<int>(sizeof(utf8) - 1), nullptr, nullptr);
    if (conv <= 0) {
        WriteFormattedLine("<WideCharToMultiByte failed>");
        return;
    }
    WriteFormattedLine(utf8);
}
