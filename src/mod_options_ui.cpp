#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <algorithm>
#include <cwchar>
#include <cwctype>
#include <string>
#include <vector>

#include "MinHook.h"
#include "mod_options_ui.h"
#include "dshow_lav_hook.h"
#include "ffmpeg_export.h"
#include "picasa_raw_hook.h"
#include "log.h"
#include "mod_version.h"

namespace {

constexpr UINT kCmdModOptions = 0xE901;
constexpr wchar_t kOptionsMenuLabel[] = L"PicasaMod Options...\tCtrl+Shift+M";
constexpr wchar_t kOptionsWndClass[]  = L"PicasaVideoModOptionsWnd";

// Control IDs
enum CtrlId : int {
    ID_TAB = 100,

    // Tab 0: Status
    ID_STAT_VERSION = 200,
    ID_STAT_LAV,
    ID_STAT_FFMPEG,
    ID_STAT_RAW,
    ID_STAT_LENS,
    ID_STAT_INI,
    ID_STAT_DIR,

    // Tab 0: RAW
    ID_CHK_ENABLE_LIBRAW = 301,
    ID_CHK_USE_HELPER64,
    ID_CHK_USE_CAM_WB,
    ID_CHK_AUTO_BRIGHT,
    ID_CHK_PREVIEW_HALF,
    ID_CHK_HALF_SIZE,
    ID_CMB_HIGHLIGHT,
    ID_CMB_DEMOSAIC,
    ID_CMB_FBDD,
    ID_CMB_MAX_CONC,
    ID_EDT_WAVELET,
    ID_EDT_IDLE_EXIT,
    ID_CHK_LENS_CORR,
    ID_CHK_LENS_VIG,
    ID_CHK_LENS_AUTOSCALE,
    ID_CHK_MATCH_CAM_LOOK,
    ID_EDT_EXPOSURE_EV,

    // Tab 1: Video Export & Logs
    ID_CMB_ENGINE = 401,
    ID_CMB_MODE,
    ID_EDT_CRF,
    ID_CMB_PRESET,
    ID_CMB_AUDIO_BR,
    ID_EDT_MAX_HEIGHT,
    ID_CHK_SQUARE_PIX,
    ID_CHK_KEEP_TS,
    ID_EDT_EXTRA_ARGS,
    ID_EDT_FFMPEG_PATH,
    ID_CHK_VERBOSE_LOG,
    ID_BTN_OPEN_INI,
    ID_BTN_OPEN_LOGS,
    ID_BTN_OPEN_MODS,

    // Bottom buttons
    ID_BTN_RESET = 501,
    ID_BTN_OK,
    ID_BTN_CANCEL,
    ID_BTN_APPLY
};

struct OptionsData {
    // General
    bool verboseLog = false;

    // Export
    std::wstring engine = L"ffmpeg";
    std::wstring ffmpegPath;
    std::wstring mode = L"h264";
    int crf = 18;
    std::wstring preset = L"medium";
    std::wstring audioBitrate = L"192k";
    bool squarePixels = true;
    int maxHeight = 0;
    bool keepFileTimestamps = true;
    std::wstring extraArgs;

    // Raw
    bool enableLibRaw = true;
    bool use64BitHelper = true;
    bool useCameraWB = true;
    bool autoBright = false;
    int highlightMode = 0;
    int fbddNoiseReduction = 1;
    std::wstring waveletDenoise = L"0";
    int demosaicQuality = 2;
    bool halfSize = false;
    bool previewHalfSize = true;
    bool lensCorrection = true;
    bool lensVignetting = true;
    bool lensAutoScale = true;
    bool matchCameraLook = true;
    std::wstring exposureEV = L"0.0";
    int helperIdleExitSeconds = 60;
    int helperMaxConcurrent = 3;
};

struct DialogState {
    HWND hwnd = nullptr;
    HWND tab = nullptr;
    HFONT font = nullptr;
    HFONT boldFont = nullptr;
    HBRUSH bgBrush = nullptr;
    std::vector<HWND> tabControls[4];
    OptionsData initial;
    bool savedAny = false;
};

using FnSetMenu = BOOL (WINAPI*)(HWND, HMENU);
FnSetMenu g_origSetMenu = nullptr;
HWND g_mainHwnd = nullptr;
WNDPROC g_origMainWndProc = nullptr;
HHOOK g_getMsgHook = nullptr;
HWND g_dialogHwnd = nullptr;
bool g_classRegistered = false;

void ShowModOptionsDialog(HWND hOwner);

std::wstring GetExeDirW() {
    wchar_t buf[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return L"";
    std::wstring p(buf, len);
    size_t pos = p.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"" : p.substr(0, pos);
}

std::wstring StripAmpersand(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t c : s) {
        if (c != L'&') out.push_back(c);
    }
    return out;
}

bool MenuContainsCommand(HMENU hMenu, UINT cmdId) {
    if (!hMenu) return false;
    int count = GetMenuItemCount(hMenu);
    for (int i = 0; i < count; ++i) {
        MENUITEMINFOW mii = {};
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_ID;
        if (GetMenuItemInfoW(hMenu, static_cast<UINT>(i), TRUE, &mii) && mii.wID == cmdId) {
            return true;
        }
    }
    return false;
}

HMENU FindToolsSubmenu(HMENU hMenuBar) {
    if (!hMenuBar) return nullptr;
    int count = GetMenuItemCount(hMenuBar);
    if (count < 2) return nullptr;

    for (int i = 0; i < count; ++i) {
        wchar_t label[128] = {};
        if (GetMenuStringW(hMenuBar, static_cast<UINT>(i), label, 128, MF_BYPOSITION) > 0) {
            std::wstring clean = StripAmpersand(label);
            if (_wcsicmp(clean.c_str(), L"Tools") == 0) {
                return GetSubMenu(hMenuBar, i);
            }
        }
    }
    // Fallback for localized Picasa builds: item right before Help
    if (count >= 5) {
        return GetSubMenu(hMenuBar, count - 2);
    }
    return nullptr;
}

void EnsureToolsMenuItem(HMENU hMenuBar) {
    HMENU hTools = FindToolsSubmenu(hMenuBar);
    if (!hTools || MenuContainsCommand(hTools, kCmdModOptions)) {
        return;
    }
    AppendMenuW(hTools, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hTools, MF_STRING, kCmdModOptions, kOptionsMenuLabel);
    LogVerbosePrintf("ModOptionsUI: added Tools -> PicasaMod Options... menu item");
}

LRESULT CALLBACK GetMsgHookProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && wParam == PM_REMOVE && lParam != 0) {
        auto* msg = reinterpret_cast<MSG*>(lParam);
        if (msg->message == WM_KEYDOWN && msg->wParam == 'M') {
            const bool ctrlDown  = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shiftDown = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            const bool altDown   = (GetKeyState(VK_MENU) & 0x8000) != 0;
            const bool isRepeat  = (msg->lParam & (1 << 30)) != 0;
            if (ctrlDown && shiftDown && !altDown && !isRepeat) {
                HWND hTarget = g_mainHwnd ? g_mainHwnd : GetActiveWindow();
                if (hTarget && (GetWindowThreadProcessId(hTarget, nullptr) == GetCurrentThreadId())) {
                    PostMessageW(hTarget, WM_COMMAND, MAKEWPARAM(kCmdModOptions, 0), 0);
                    msg->message = WM_NULL;
                }
            }
        }
    }
    return CallNextHookEx(g_getMsgHook, nCode, wParam, lParam);
}

LRESULT CALLBACK MainWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_INITMENUPOPUP) {
        HMENU hMenuBar = GetMenu(hWnd);
        if (hMenuBar) {
            EnsureToolsMenuItem(hMenuBar);
        }
    } else if (msg == WM_COMMAND && LOWORD(wParam) == kCmdModOptions) {
        ShowModOptionsDialog(hWnd);
        return 0;
    } else if (msg == WM_NCDESTROY) {
        WNDPROC orig = g_origMainWndProc;
        if (g_getMsgHook) {
            UnhookWindowsHookEx(g_getMsgHook);
            g_getMsgHook = nullptr;
        }
        if (orig) {
            SetWindowLongPtrW(hWnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(orig));
        }
        g_mainHwnd = nullptr;
        g_origMainWndProc = nullptr;
        return orig ? CallWindowProcW(orig, hWnd, msg, wParam, lParam)
                    : DefWindowProcW(hWnd, msg, wParam, lParam);
    }

    return g_origMainWndProc
        ? CallWindowProcW(g_origMainWndProc, hWnd, msg, wParam, lParam)
        : DefWindowProcW(hWnd, msg, wParam, lParam);
}

BOOL WINAPI Hook_SetMenu(HWND hWnd, HMENU hMenu) {
    BOOL ok = g_origSetMenu ? g_origSetMenu(hWnd, hMenu) : FALSE;
    if (ok && hWnd && hMenu && GetMenuItemCount(hMenu) >= 5) {
        EnsureToolsMenuItem(hMenu);
        if (g_mainHwnd == nullptr && GetWindowThreadProcessId(hWnd, nullptr) == GetCurrentThreadId()) {
            LONG_PTR prev = SetWindowLongPtrW(hWnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&MainWndProc));
            if (prev != 0 && prev != reinterpret_cast<LONG_PTR>(&MainWndProc)) {
                g_mainHwnd = hWnd;
                g_origMainWndProc = reinterpret_cast<WNDPROC>(prev);
                g_getMsgHook = SetWindowsHookExW(
                    WH_GETMESSAGE, GetMsgHookProc, nullptr, GetCurrentThreadId());
                LogVerbosePrintf("ModOptionsUI: subclassed main window %p (hotkey hook=%s)",
                    static_cast<void*>(hWnd), g_getMsgHook ? "ok" : "failed");
            }
        }
    }
    return ok;
}

// --- INI read/write helpers ---

std::wstring ReadIniStr(const std::wstring& ini, const wchar_t* sec, const wchar_t* key, const wchar_t* defVal) {
    wchar_t buf[1024] = {};
    GetPrivateProfileStringW(sec, key, defVal, buf, 1024, ini.c_str());
    return buf;
}

void WriteIniInt(const std::wstring& ini, const wchar_t* sec, const wchar_t* key, int val) {
    wchar_t buf[32] = {};
    swprintf_s(buf, L"%d", val);
    WritePrivateProfileStringW(sec, key, buf, ini.c_str());
}

OptionsData LoadOptionsFromIni() {
    OptionsData d;
    std::wstring ini = GetActiveIniPath();
    if (ini.empty()) return d;

    d.verboseLog = GetPrivateProfileIntW(L"General", L"VerboseLog", 0, ini.c_str()) != 0;

    d.engine = ReadIniStr(ini, L"Export", L"Engine", L"ffmpeg");
    d.ffmpegPath = ReadIniStr(ini, L"Export", L"FfmpegPath", L"");
    d.mode = ReadIniStr(ini, L"Export", L"Mode", L"h264");
    d.crf = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"Export", L"Crf", 18, ini.c_str())), 0, 51);
    d.preset = ReadIniStr(ini, L"Export", L"Preset", L"medium");
    d.audioBitrate = ReadIniStr(ini, L"Export", L"AudioBitrate", L"192k");
    d.squarePixels = GetPrivateProfileIntW(L"Export", L"SquarePixels", 1, ini.c_str()) != 0;
    d.maxHeight = std::max(0, static_cast<int>(GetPrivateProfileIntW(L"Export", L"MaxHeight", 0, ini.c_str())));
    d.keepFileTimestamps = GetPrivateProfileIntW(L"Export", L"KeepFileTimestamps", 1, ini.c_str()) != 0;
    d.extraArgs = ReadIniStr(ini, L"Export", L"ExtraArgs", L"");

    d.enableLibRaw = GetPrivateProfileIntW(L"Raw", L"EnableLibRaw", 1, ini.c_str()) != 0;
    d.use64BitHelper = GetPrivateProfileIntW(L"Raw", L"Use64BitHelper", 1, ini.c_str()) != 0;
    d.useCameraWB = GetPrivateProfileIntW(L"Raw", L"UseCameraWB", 1, ini.c_str()) != 0;
    d.autoBright = GetPrivateProfileIntW(L"Raw", L"AutoBright", 0, ini.c_str()) != 0;
    d.highlightMode = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"Raw", L"HighlightMode", 0, ini.c_str())), 0, 9);
    d.fbddNoiseReduction = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"Raw", L"FbddNoiseReduction", 1, ini.c_str())), 0, 2);
    d.waveletDenoise = ReadIniStr(ini, L"Raw", L"WaveletDenoise", L"0");
    d.demosaicQuality = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"Raw", L"DemosaicQuality", 2, ini.c_str())), 0, 12);
    d.halfSize = GetPrivateProfileIntW(L"Raw", L"HalfSize", 0, ini.c_str()) != 0;
    d.previewHalfSize = GetPrivateProfileIntW(L"Raw", L"PreviewHalfSize", 1, ini.c_str()) != 0;
    d.lensCorrection = GetPrivateProfileIntW(L"Raw", L"LensCorrection", 1, ini.c_str()) != 0;
    d.lensVignetting = GetPrivateProfileIntW(L"Raw", L"LensVignetting", 1, ini.c_str()) != 0;
    d.lensAutoScale = GetPrivateProfileIntW(L"Raw", L"LensAutoScale", 1, ini.c_str()) != 0;
    d.matchCameraLook = GetPrivateProfileIntW(L"Raw", L"MatchCameraLook", 1, ini.c_str()) != 0;
    d.exposureEV = ReadIniStr(ini, L"Raw", L"ExposureEV", L"0.0");
    d.helperIdleExitSeconds = std::max(0, static_cast<int>(GetPrivateProfileIntW(L"Raw", L"HelperIdleExitSeconds", 60, ini.c_str())));
    d.helperMaxConcurrent = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"Raw", L"HelperMaxConcurrent", 3, ini.c_str())), 1, 8);
    return d;
}

bool SaveOptionsToIni(const OptionsData& d) {
    std::wstring ini = GetActiveIniPath();
    if (ini.empty()) return false;

    size_t slash = ini.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        CreateDirectoryW(ini.substr(0, slash).c_str(), nullptr);
    }

    WriteIniInt(ini, L"General", L"VerboseLog", d.verboseLog ? 1 : 0);
    LogSetVerbose(d.verboseLog);

    WritePrivateProfileStringW(L"Export", L"Engine", d.engine.c_str(), ini.c_str());
    WritePrivateProfileStringW(L"Export", L"FfmpegPath", d.ffmpegPath.c_str(), ini.c_str());
    WritePrivateProfileStringW(L"Export", L"Mode", d.mode.c_str(), ini.c_str());
    WriteIniInt(ini, L"Export", L"Crf", std::clamp(d.crf, 0, 51));
    WritePrivateProfileStringW(L"Export", L"Preset", d.preset.c_str(), ini.c_str());
    WritePrivateProfileStringW(L"Export", L"AudioBitrate", d.audioBitrate.c_str(), ini.c_str());
    WriteIniInt(ini, L"Export", L"SquarePixels", d.squarePixels ? 1 : 0);
    WriteIniInt(ini, L"Export", L"MaxHeight", std::max(0, d.maxHeight));
    WriteIniInt(ini, L"Export", L"KeepFileTimestamps", d.keepFileTimestamps ? 1 : 0);
    WritePrivateProfileStringW(L"Export", L"ExtraArgs", d.extraArgs.c_str(), ini.c_str());

    WriteIniInt(ini, L"Raw", L"EnableLibRaw", d.enableLibRaw ? 1 : 0);
    WriteIniInt(ini, L"Raw", L"Use64BitHelper", d.use64BitHelper ? 1 : 0);
    WriteIniInt(ini, L"Raw", L"UseCameraWB", d.useCameraWB ? 1 : 0);
    WriteIniInt(ini, L"Raw", L"AutoBright", d.autoBright ? 1 : 0);
    WriteIniInt(ini, L"Raw", L"HighlightMode", std::clamp(d.highlightMode, 0, 9));
    WriteIniInt(ini, L"Raw", L"FbddNoiseReduction", std::clamp(d.fbddNoiseReduction, 0, 2));
    WritePrivateProfileStringW(L"Raw", L"WaveletDenoise", d.waveletDenoise.c_str(), ini.c_str());
    WriteIniInt(ini, L"Raw", L"DemosaicQuality", std::clamp(d.demosaicQuality, 0, 12));
    WriteIniInt(ini, L"Raw", L"HalfSize", d.halfSize ? 1 : 0);
    WriteIniInt(ini, L"Raw", L"PreviewHalfSize", d.previewHalfSize ? 1 : 0);
    WriteIniInt(ini, L"Raw", L"LensCorrection", d.lensCorrection ? 1 : 0);
    WriteIniInt(ini, L"Raw", L"LensVignetting", d.lensVignetting ? 1 : 0);
    WriteIniInt(ini, L"Raw", L"LensAutoScale", d.lensAutoScale ? 1 : 0);
    WriteIniInt(ini, L"Raw", L"MatchCameraLook", d.matchCameraLook ? 1 : 0);
    WritePrivateProfileStringW(L"Raw", L"ExposureEV", d.exposureEV.c_str(), ini.c_str());
    WriteIniInt(ini, L"Raw", L"HelperIdleExitSeconds", std::max(0, d.helperIdleExitSeconds));
    WriteIniInt(ini, L"Raw", L"HelperMaxConcurrent", std::clamp(d.helperMaxConcurrent, 1, 8));
    return true;
}

int CountLensfunXmlFiles() {
    std::wstring exeDir = GetExeDirW();
    if (exeDir.empty()) return 0;
    std::wstring pattern = exeDir + L"\\mods\\raw\\lensfun\\*.xml";
    WIN32_FIND_DATAW fd = {};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return 0;
    int count = 0;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            ++count;
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    return count;
}

// --- Control helpers ---

HWND AddCtrl(
    DialogState& st,
    int tabIndex,
    const wchar_t* cls,
    const wchar_t* text,
    DWORD style,
    DWORD exStyle,
    int x, int y, int w, int h,
    int id) {
    HWND ctrl = CreateWindowExW(
        exStyle, cls, text, WS_CHILD | WS_VISIBLE | style,
        x, y, w, h, st.hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        nullptr, nullptr);
    if (ctrl && st.font) {
        SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(st.font), TRUE);
    }
    if (ctrl && tabIndex >= 0 && tabIndex < 4) {
        st.tabControls[tabIndex].push_back(ctrl);
    }
    return ctrl;
}

void AddComboItemInt(HWND cmb, const wchar_t* label, int value) {
    LRESULT idx = SendMessageW(cmb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
    if (idx >= 0) {
        SendMessageW(cmb, CB_SETITEMDATA, static_cast<WPARAM>(idx), static_cast<LPARAM>(value));
    }
}

void SelectComboInt(HWND cmb, int value) {
    LRESULT count = SendMessageW(cmb, CB_GETCOUNT, 0, 0);
    for (LRESULT i = 0; i < count; ++i) {
        if (static_cast<int>(SendMessageW(cmb, CB_GETITEMDATA, static_cast<WPARAM>(i), 0)) == value) {
            SendMessageW(cmb, CB_SETCURSEL, static_cast<WPARAM>(i), 0);
            return;
        }
    }
    if (count > 0) SendMessageW(cmb, CB_SETCURSEL, 0, 0);
}

int GetComboInt(HWND cmb, int fallback) {
    LRESULT sel = SendMessageW(cmb, CB_GETCURSEL, 0, 0);
    if (sel < 0) return fallback;
    return static_cast<int>(SendMessageW(cmb, CB_GETITEMDATA, static_cast<WPARAM>(sel), 0));
}

void SelectComboStr(HWND cmb, const std::wstring& val) {
    LRESULT idx = SendMessageW(cmb, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1), reinterpret_cast<LPARAM>(val.c_str()));
    if (idx >= 0) {
        SendMessageW(cmb, CB_SETCURSEL, static_cast<WPARAM>(idx), 0);
    } else {
        SetWindowTextW(cmb, val.c_str());
    }
}

std::wstring GetWndTextW(HWND hwnd) {
    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return L"";
    std::wstring s(len + 1, L'\0');
    int copied = GetWindowTextW(hwnd, &s[0], len + 1);
    s.resize(copied > 0 ? copied : 0);
    return s;
}

void SetCheck(HWND dlg, int id, bool checked) {
    SendDlgItemMessageW(dlg, id, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
}

bool GetCheck(HWND dlg, int id) {
    return SendDlgItemMessageW(dlg, id, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

void SwitchTab(DialogState& st, int index) {
    for (int t = 0; t < 4; ++t) {
        const int cmd = (t == index) ? SW_SHOW : SW_HIDE;
        for (HWND h : st.tabControls[t]) {
            ShowWindow(h, cmd);
        }
    }
}

std::wstring MakeRelativeToExeDir(const std::wstring& fullPath) {
    std::wstring exeDir = GetExeDirW();
    if (exeDir.empty() || fullPath.empty()) return fullPath;
    if (exeDir.back() != L'\\' && exeDir.back() != L'/') {
        exeDir.push_back(L'\\');
    }
    if (fullPath.size() > exeDir.size() && _wcsnicmp(fullPath.c_str(), exeDir.c_str(), exeDir.size()) == 0) {
        return fullPath.substr(exeDir.size());
    }
    return fullPath;
}

void PopulateStatus(HWND dlg) {
    SetDlgItemTextW(dlg, ID_STAT_VERSION, PICASAMOD_NAME_W L" " PICASAMOD_VERSION_W);

    SetDlgItemTextW(dlg, ID_STAT_LAV,
        IsPortableLavAvailable()
            ? L"Working (mods\\lav\\)"
            : L"Not found (using system DirectShow)");

    std::wstring ffPath = GetFfmpegResolvedPath();
    if (IsFfmpegExportActive() && !ffPath.empty()) {
        std::wstring label = L"Working (" + MakeRelativeToExeDir(ffPath) + L")";
        SetDlgItemTextW(dlg, ID_STAT_FFMPEG, label.c_str());
    } else {
        SetDlgItemTextW(dlg, ID_STAT_FFMPEG, L"Legacy WMV (ffmpeg.exe not active)");
    }

    bool helper64 = false, local32 = false, rawActive = false;
    GetRawEngineStatus(helper64, local32, rawActive);
    if (rawActive && helper64 && local32) {
        SetDlgItemTextW(dlg, ID_STAT_RAW, L"Working (mods\\raw\\x64\\ + mods\\raw\\libraw.dll fallback)");
    } else if (rawActive && helper64) {
        SetDlgItemTextW(dlg, ID_STAT_RAW, L"Working (mods\\raw\\x64\\)");
    } else if (rawActive && local32) {
        SetDlgItemTextW(dlg, ID_STAT_RAW, L"Working (mods\\raw\\libraw.dll)");
    } else {
        SetDlgItemTextW(dlg, ID_STAT_RAW, L"Legacy built-in dcraw");
    }

    int xmlCount = CountLensfunXmlFiles();
    wchar_t lensBuf[160] = {};
    if (xmlCount > 0) {
        swprintf_s(lensBuf, L"DNG + Sony ARW + %d Lensfun XML in mods\\raw\\lensfun\\", xmlCount);
    } else {
        swprintf_s(lensBuf, L"DNG + Sony ARW ready (no XML in mods\\raw\\lensfun\\)");
    }
    SetDlgItemTextW(dlg, ID_STAT_LENS, lensBuf);

    SetDlgItemTextW(dlg, ID_STAT_INI, GetActiveIniPath().c_str());
    SetDlgItemTextW(dlg, ID_STAT_DIR, GetExeDirW().c_str());
}

void PopulateControls(HWND dlg, const OptionsData& d) {
    SetCheck(dlg, ID_CHK_ENABLE_LIBRAW,  d.enableLibRaw);
    SetCheck(dlg, ID_CHK_USE_HELPER64,   d.use64BitHelper);
    SetCheck(dlg, ID_CHK_USE_CAM_WB,     d.useCameraWB);
    SetCheck(dlg, ID_CHK_AUTO_BRIGHT,    d.autoBright);
    SetCheck(dlg, ID_CHK_PREVIEW_HALF,   d.previewHalfSize);
    SetCheck(dlg, ID_CHK_HALF_SIZE,      d.halfSize);
    SelectComboInt(GetDlgItem(dlg, ID_CMB_HIGHLIGHT), d.highlightMode);
    SelectComboInt(GetDlgItem(dlg, ID_CMB_DEMOSAIC),  d.demosaicQuality);
    SelectComboInt(GetDlgItem(dlg, ID_CMB_FBDD),      d.fbddNoiseReduction);
    SelectComboInt(GetDlgItem(dlg, ID_CMB_MAX_CONC),  d.helperMaxConcurrent);
    SetDlgItemTextW(dlg, ID_EDT_WAVELET, d.waveletDenoise.c_str());
    wchar_t numBuf[32] = {};
    swprintf_s(numBuf, L"%d", d.helperIdleExitSeconds);
    SetDlgItemTextW(dlg, ID_EDT_IDLE_EXIT, numBuf);
    SetCheck(dlg, ID_CHK_LENS_CORR,      d.lensCorrection);
    SetCheck(dlg, ID_CHK_LENS_VIG,       d.lensVignetting);
    SetCheck(dlg, ID_CHK_LENS_AUTOSCALE, d.lensAutoScale);
    SetCheck(dlg, ID_CHK_MATCH_CAM_LOOK, d.matchCameraLook);
    SetDlgItemTextW(dlg, ID_EDT_EXPOSURE_EV, d.exposureEV.c_str());

    SelectComboStr(GetDlgItem(dlg, ID_CMB_ENGINE),   d.engine);
    SelectComboStr(GetDlgItem(dlg, ID_CMB_MODE),     d.mode);
    swprintf_s(numBuf, L"%d", d.crf);
    SetDlgItemTextW(dlg, ID_EDT_CRF, numBuf);
    SelectComboStr(GetDlgItem(dlg, ID_CMB_PRESET),   d.preset);
    SelectComboStr(GetDlgItem(dlg, ID_CMB_AUDIO_BR), d.audioBitrate);
    swprintf_s(numBuf, L"%d", d.maxHeight);
    SetDlgItemTextW(dlg, ID_EDT_MAX_HEIGHT, numBuf);
    SetCheck(dlg, ID_CHK_SQUARE_PIX, d.squarePixels);
    SetCheck(dlg, ID_CHK_KEEP_TS,    d.keepFileTimestamps);
    SetDlgItemTextW(dlg, ID_EDT_EXTRA_ARGS,  d.extraArgs.c_str());
    SetDlgItemTextW(dlg, ID_EDT_FFMPEG_PATH, d.ffmpegPath.c_str());
    SetCheck(dlg, ID_CHK_VERBOSE_LOG, d.verboseLog);
}

OptionsData ReadControls(HWND dlg) {
    OptionsData d;
    d.enableLibRaw    = GetCheck(dlg, ID_CHK_ENABLE_LIBRAW);
    d.use64BitHelper  = GetCheck(dlg, ID_CHK_USE_HELPER64);
    d.useCameraWB     = GetCheck(dlg, ID_CHK_USE_CAM_WB);
    d.autoBright      = GetCheck(dlg, ID_CHK_AUTO_BRIGHT);
    d.previewHalfSize = GetCheck(dlg, ID_CHK_PREVIEW_HALF);
    d.halfSize        = GetCheck(dlg, ID_CHK_HALF_SIZE);
    d.highlightMode      = GetComboInt(GetDlgItem(dlg, ID_CMB_HIGHLIGHT), 0);
    d.demosaicQuality    = GetComboInt(GetDlgItem(dlg, ID_CMB_DEMOSAIC), 2);
    d.fbddNoiseReduction = GetComboInt(GetDlgItem(dlg, ID_CMB_FBDD), 1);
    d.helperMaxConcurrent = GetComboInt(GetDlgItem(dlg, ID_CMB_MAX_CONC), 3);

    std::wstring wl = GetWndTextW(GetDlgItem(dlg, ID_EDT_WAVELET));
    d.waveletDenoise = wl.empty() ? L"0" : wl;
    d.helperIdleExitSeconds = std::max(0, static_cast<int>(wcstol(GetWndTextW(GetDlgItem(dlg, ID_EDT_IDLE_EXIT)).c_str(), nullptr, 10)));

    d.lensCorrection = GetCheck(dlg, ID_CHK_LENS_CORR);
    d.lensVignetting = GetCheck(dlg, ID_CHK_LENS_VIG);
    d.lensAutoScale  = GetCheck(dlg, ID_CHK_LENS_AUTOSCALE);
    d.matchCameraLook = GetCheck(dlg, ID_CHK_MATCH_CAM_LOOK);
    std::wstring evStr = GetWndTextW(GetDlgItem(dlg, ID_EDT_EXPOSURE_EV));
    double evVal = std::clamp(wcstod(evStr.c_str(), nullptr), -3.0, 3.0);
    wchar_t evFmt[32] = {};
    swprintf_s(evFmt, L"%.2f", evVal);
    d.exposureEV = evFmt;

    d.engine = GetWndTextW(GetDlgItem(dlg, ID_CMB_ENGINE));
    if (d.engine.empty()) d.engine = L"ffmpeg";
    d.mode = GetWndTextW(GetDlgItem(dlg, ID_CMB_MODE));
    if (d.mode.empty()) d.mode = L"h264";
    d.crf = std::clamp(static_cast<int>(wcstol(GetWndTextW(GetDlgItem(dlg, ID_EDT_CRF)).c_str(), nullptr, 10)), 0, 51);
    d.preset = GetWndTextW(GetDlgItem(dlg, ID_CMB_PRESET));
    if (d.preset.empty()) d.preset = L"medium";
    d.audioBitrate = GetWndTextW(GetDlgItem(dlg, ID_CMB_AUDIO_BR));
    if (d.audioBitrate.empty()) d.audioBitrate = L"192k";
    d.maxHeight = std::max(0, static_cast<int>(wcstol(GetWndTextW(GetDlgItem(dlg, ID_EDT_MAX_HEIGHT)).c_str(), nullptr, 10)));
    d.squarePixels = GetCheck(dlg, ID_CHK_SQUARE_PIX);
    d.keepFileTimestamps = GetCheck(dlg, ID_CHK_KEEP_TS);
    d.extraArgs = GetWndTextW(GetDlgItem(dlg, ID_EDT_EXTRA_ARGS));
    d.ffmpegPath = GetWndTextW(GetDlgItem(dlg, ID_EDT_FFMPEG_PATH));
    d.verboseLog = GetCheck(dlg, ID_CHK_VERBOSE_LOG);
    return d;
}

bool NeedsRestart(const OptionsData& a, const OptionsData& b) {
    return a.enableLibRaw != b.enableLibRaw ||
           a.use64BitHelper != b.use64BitHelper ||
           a.verboseLog != b.verboseLog ||
           _wcsicmp(a.engine.c_str(), b.engine.c_str()) != 0;
}

void BuildDialogControls(DialogState& st) {
    st.tab = CreateWindowExW(
        0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP,
        10, 10, 580, 448, st.hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_TAB)),
        nullptr, nullptr);
    if (st.font) SendMessageW(st.tab, WM_SETFONT, reinterpret_cast<WPARAM>(st.font), TRUE);

    TCITEMW tie = {};
    tie.mask = TCIF_TEXT;
    tie.pszText = const_cast<wchar_t*>(L"Status");
    SendMessageW(st.tab, TCM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&tie));
    tie.pszText = const_cast<wchar_t*>(L"RAW");
    SendMessageW(st.tab, TCM_INSERTITEMW, 1, reinterpret_cast<LPARAM>(&tie));
    tie.pszText = const_cast<wchar_t*>(L"Video Export");
    SendMessageW(st.tab, TCM_INSERTITEMW, 2, reinterpret_cast<LPARAM>(&tie));
    tie.pszText = const_cast<wchar_t*>(L"Logs");
    SendMessageW(st.tab, TCM_INSERTITEMW, 3, reinterpret_cast<LPARAM>(&tie));

    // --- Tab 0: Status ---
    AddCtrl(st, 0, L"BUTTON", L"Component Status", BS_GROUPBOX, 0, 22, 42, 556, 174, 0);
    AddCtrl(st, 0, L"STATIC", L"Mod Version:", SS_LEFT, 0, 36, 70, 150, 18, 0);
    AddCtrl(st, 0, L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, 0, 192, 70, 372, 18, ID_STAT_VERSION);
    AddCtrl(st, 0, L"STATIC", L"Video Playback (LAV):", SS_LEFT, 0, 36, 98, 150, 18, 0);
    AddCtrl(st, 0, L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, 0, 192, 98, 372, 18, ID_STAT_LAV);
    AddCtrl(st, 0, L"STATIC", L"Movie Export (FFmpeg):", SS_LEFT, 0, 36, 126, 150, 18, 0);
    AddCtrl(st, 0, L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, 0, 192, 126, 372, 18, ID_STAT_FFMPEG);
    AddCtrl(st, 0, L"STATIC", L"RAW Decoder (LibRaw):", SS_LEFT, 0, 36, 154, 150, 18, 0);
    AddCtrl(st, 0, L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, 0, 192, 154, 372, 18, ID_STAT_RAW);
    AddCtrl(st, 0, L"STATIC", L"Lens Profiles:", SS_LEFT, 0, 36, 182, 150, 18, 0);
    AddCtrl(st, 0, L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, 0, 192, 182, 372, 18, ID_STAT_LENS);

    AddCtrl(st, 0, L"BUTTON", L"Configuration", BS_GROUPBOX, 0, 22, 226, 556, 102, 0);
    AddCtrl(st, 0, L"STATIC", L"Config file:", SS_LEFT, 0, 36, 256, 110, 18, 0);
    AddCtrl(st, 0, L"STATIC", L"", SS_LEFT | SS_PATHELLIPSIS, 0, 152, 256, 412, 18, ID_STAT_INI);
    AddCtrl(st, 0, L"STATIC", L"Picasa folder:", SS_LEFT, 0, 36, 286, 110, 18, 0);
    AddCtrl(st, 0, L"STATIC", L"", SS_LEFT | SS_PATHELLIPSIS, 0, 152, 286, 412, 18, ID_STAT_DIR);

    // --- Tab 1: RAW ---
    AddCtrl(st, 1, L"BUTTON", L"RAW Decoding", BS_GROUPBOX, 0, 22, 42, 556, 282, 0);
    AddCtrl(st, 1, L"BUTTON", L"Enable LibRaw decoder *", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 36, 66, 200, 20, ID_CHK_ENABLE_LIBRAW);
    AddCtrl(st, 1, L"BUTTON", L"Use 64-bit out-of-process helper *", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 252, 66, 260, 20, ID_CHK_USE_HELPER64);
    AddCtrl(st, 1, L"BUTTON", L"Use camera white balance", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 36, 92, 200, 20, ID_CHK_USE_CAM_WB);
    AddCtrl(st, 1, L"BUTTON", L"Auto brightness (dcraw stretch)", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 252, 92, 260, 20, ID_CHK_AUTO_BRIGHT);
    AddCtrl(st, 1, L"BUTTON", L"Match embedded JPEG tone (recommended)", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 36, 118, 280, 20, ID_CHK_MATCH_CAM_LOOK);
    AddCtrl(st, 1, L"STATIC", L"Exposure bias (EV):", SS_LEFT, 0, 320, 120, 116, 18, 0);
    AddCtrl(st, 1, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 440, 117, 72, 22, ID_EDT_EXPOSURE_EV);
    AddCtrl(st, 1, L"BUTTON", L"Half-size previews (faster)", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 36, 144, 200, 20, ID_CHK_PREVIEW_HALF);
    AddCtrl(st, 1, L"BUTTON", L"Always decode half-size", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 252, 144, 260, 20, ID_CHK_HALF_SIZE);

    AddCtrl(st, 1, L"STATIC", L"Highlight mode:", SS_LEFT, 0, 36, 178, 112, 18, 0);
    HWND cmbHi = AddCtrl(st, 1, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0, 152, 175, 154, 180, ID_CMB_HIGHLIGHT);
    AddComboItemInt(cmbHi, L"0 - Clip (default)", 0);
    AddComboItemInt(cmbHi, L"1 - Unclip", 1);
    AddComboItemInt(cmbHi, L"2 - Blend", 2);
    AddComboItemInt(cmbHi, L"3 - Rebuild 3", 3);
    AddComboItemInt(cmbHi, L"4 - Rebuild 4", 4);
    AddComboItemInt(cmbHi, L"5 - Rebuild 5", 5);
    AddComboItemInt(cmbHi, L"6 - Rebuild 6", 6);
    AddComboItemInt(cmbHi, L"7 - Rebuild 7", 7);
    AddComboItemInt(cmbHi, L"8 - Rebuild 8", 8);
    AddComboItemInt(cmbHi, L"9 - Rebuild 9", 9);

    AddCtrl(st, 1, L"STATIC", L"Demosaic:", SS_LEFT, 0, 320, 178, 90, 18, 0);
    HWND cmbDm = AddCtrl(st, 1, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0, 412, 175, 152, 160, ID_CMB_DEMOSAIC);
    AddComboItemInt(cmbDm, L"0 - Linear (fast)", 0);
    AddComboItemInt(cmbDm, L"2 - PPG (default)", 2);
    AddComboItemInt(cmbDm, L"3 - AHD", 3);
    AddComboItemInt(cmbDm, L"11 - DHT", 11);
    AddComboItemInt(cmbDm, L"12 - AAHD", 12);

    AddCtrl(st, 1, L"STATIC", L"FBDD denoise:", SS_LEFT, 0, 36, 210, 112, 18, 0);
    HWND cmbFb = AddCtrl(st, 1, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0, 152, 207, 154, 120, ID_CMB_FBDD);
    AddComboItemInt(cmbFb, L"0 - Off", 0);
    AddComboItemInt(cmbFb, L"1 - Light (default)", 1);
    AddComboItemInt(cmbFb, L"2 - Full", 2);

    AddCtrl(st, 1, L"STATIC", L"Max concurrent:", SS_LEFT, 0, 320, 210, 92, 18, 0);
    HWND cmbMc = AddCtrl(st, 1, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0, 412, 207, 152, 160, ID_CMB_MAX_CONC);
    for (int i = 1; i <= 8; ++i) {
        wchar_t lbl[16] = {};
        swprintf_s(lbl, L"%d", i);
        AddComboItemInt(cmbMc, lbl, i);
    }

    AddCtrl(st, 1, L"STATIC", L"Wavelet denoise:", SS_LEFT, 0, 36, 243, 112, 18, 0);
    AddCtrl(st, 1, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 152, 240, 96, 22, ID_EDT_WAVELET);
    AddCtrl(st, 1, L"STATIC", L"Helper idle exit (s):", SS_LEFT, 0, 290, 243, 118, 18, 0);
    AddCtrl(st, 1, L"EDIT", L"", ES_NUMBER | ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 412, 240, 96, 22, ID_EDT_IDLE_EXIT);

    AddCtrl(st, 1, L"STATIC",
        L"Tip: Match embedded JPEG tone keeps dark night skies safe while lifting flat RAWs closer to your camera preview. "
        L"Exposure bias (-3.0 to +3.0) adds on top of DNG/camera baseline EV.",
        SS_LEFT, 0, 36, 274, 526, 36, 0);

    AddCtrl(st, 1, L"BUTTON", L"Lens Correction", BS_GROUPBOX, 0, 22, 334, 556, 96, 0);
    AddCtrl(st, 1, L"BUTTON", L"Enable lens correction", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 36, 358, 170, 20, ID_CHK_LENS_CORR);
    AddCtrl(st, 1, L"BUTTON", L"Radial vignetting (linear)", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 214, 358, 176, 20, ID_CHK_LENS_VIG);
    AddCtrl(st, 1, L"BUTTON", L"Auto-scale corners", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 398, 358, 166, 20, ID_CHK_LENS_AUTOSCALE);
    AddCtrl(st, 1, L"STATIC",
        L"Applies DNG OpcodeList3, Sony ARW embedded profiles, and Lensfun XML profiles in mods\\raw\\lensfun\\.",
        SS_LEFT, 0, 36, 386, 526, 32, 0);

    // --- Tab 2: Video Export ---
    AddCtrl(st, 2, L"BUTTON", L"FFmpeg Movie Export", BS_GROUPBOX, 0, 22, 42, 556, 304, 0);

    AddCtrl(st, 2, L"STATIC", L"Engine *:", SS_LEFT, 0, 36, 70, 108, 18, 0);
    HWND cmbEng = AddCtrl(st, 2, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0, 150, 67, 134, 100, ID_CMB_ENGINE);
    SendMessageW(cmbEng, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"ffmpeg"));
    SendMessageW(cmbEng, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"wmv"));

    AddCtrl(st, 2, L"STATIC", L"Mode:", SS_LEFT, 0, 304, 70, 96, 18, 0);
    HWND cmbMode = AddCtrl(st, 2, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0, 404, 67, 158, 120, ID_CMB_MODE);
    SendMessageW(cmbMode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"h264"));
    SendMessageW(cmbMode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"hevc"));
    SendMessageW(cmbMode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"copy"));

    AddCtrl(st, 2, L"STATIC", L"CRF (0-51):", SS_LEFT, 0, 36, 106, 108, 18, 0);
    AddCtrl(st, 2, L"EDIT", L"", ES_NUMBER | ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 150, 103, 134, 22, ID_EDT_CRF);

    AddCtrl(st, 2, L"STATIC", L"Preset:", SS_LEFT, 0, 304, 106, 96, 18, 0);
    HWND cmbPre = AddCtrl(st, 2, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0, 404, 103, 158, 180, ID_CMB_PRESET);
    static const wchar_t* const kPresets[] = {
        L"ultrafast", L"superfast", L"veryfast", L"faster", L"fast",
        L"medium", L"slow", L"slower", L"veryslow"
    };
    for (const wchar_t* p : kPresets) {
        SendMessageW(cmbPre, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(p));
    }

    AddCtrl(st, 2, L"STATIC", L"Audio bitrate:", SS_LEFT, 0, 36, 142, 108, 18, 0);
    HWND cmbAud = AddCtrl(st, 2, L"COMBOBOX", L"", CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP, 0, 150, 139, 134, 140, ID_CMB_AUDIO_BR);
    static const wchar_t* const kAudioRates[] = { L"128k", L"192k", L"256k", L"320k", L"copy" };
    for (const wchar_t* r : kAudioRates) {
        SendMessageW(cmbAud, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(r));
    }

    AddCtrl(st, 2, L"STATIC", L"Max height (0=orig):", SS_LEFT, 0, 304, 142, 118, 18, 0);
    AddCtrl(st, 2, L"EDIT", L"", ES_NUMBER | ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 424, 139, 138, 22, ID_EDT_MAX_HEIGHT);

    AddCtrl(st, 2, L"BUTTON", L"Convert non-square pixels to square", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 36, 178, 248, 20, ID_CHK_SQUARE_PIX);
    AddCtrl(st, 2, L"BUTTON", L"Keep source file timestamps", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 304, 178, 248, 20, ID_CHK_KEEP_TS);

    AddCtrl(st, 2, L"STATIC", L"Extra FFmpeg args:", SS_LEFT, 0, 36, 214, 118, 18, 0);
    AddCtrl(st, 2, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 160, 211, 402, 22, ID_EDT_EXTRA_ARGS);

    AddCtrl(st, 2, L"STATIC", L"FFmpeg path:", SS_LEFT, 0, 36, 248, 118, 18, 0);
    AddCtrl(st, 2, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 160, 245, 402, 22, ID_EDT_FFMPEG_PATH);

    AddCtrl(st, 2, L"STATIC",
        L"Leave FFmpeg path blank to auto-detect mods\\ffmpeg\\ffmpeg.exe, "
        L"%LOCALAPPDATA%\\PicasaMod\\ffmpeg\\ffmpeg.exe, or PATH.",
        SS_LEFT, 0, 36, 282, 526, 36, 0);

    // --- Tab 3: Logs ---
    AddCtrl(st, 3, L"BUTTON", L"Diagnostics && Files", BS_GROUPBOX, 0, 22, 42, 556, 156, 0);
    AddCtrl(st, 3, L"BUTTON", L"Enable verbose logging (DirectShow / FFmpeg / RAW timing) *", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 36, 72, 480, 20, ID_CHK_VERBOSE_LOG);
    AddCtrl(st, 3, L"BUTTON", L"Open INI File", BS_PUSHBUTTON | WS_TABSTOP, 0, 36, 112, 140, 28, ID_BTN_OPEN_INI);
    AddCtrl(st, 3, L"BUTTON", L"Open Logs Folder", BS_PUSHBUTTON | WS_TABSTOP, 0, 188, 112, 140, 28, ID_BTN_OPEN_LOGS);
    AddCtrl(st, 3, L"BUTTON", L"Open mods\\ Folder", BS_PUSHBUTTON | WS_TABSTOP, 0, 340, 112, 140, 28, ID_BTN_OPEN_MODS);
    AddCtrl(st, 3, L"STATIC",
        L"Logs are written to %TEMP%\\PicasaMod_*.log (including raw64 helper logs when active).",
        SS_LEFT, 0, 36, 158, 526, 24, 0);

    // --- Bottom bar (always visible) ---
    AddCtrl(st, -1, L"STATIC", L"* Requires restarting Picasa 3", SS_LEFT, 0, 12, 473, 210, 20, 0);
    AddCtrl(st, -1, L"BUTTON", L"Reset Defaults", BS_PUSHBUTTON | WS_TABSTOP, 0, 226, 468, 106, 28, ID_BTN_RESET);
    AddCtrl(st, -1, L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP, 0, 342, 468, 76, 28, ID_BTN_OK);
    AddCtrl(st, -1, L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, 0, 426, 468, 76, 28, ID_BTN_CANCEL);
    AddCtrl(st, -1, L"BUTTON", L"Apply", BS_PUSHBUTTON | WS_TABSTOP, 0, 510, 468, 76, 28, ID_BTN_APPLY);

    // Keep TabControl behind its child controls in Z-order so click/paint routing works cleanly.
    SetWindowPos(st.tab, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void OpenShellTarget(HWND owner, const std::wstring& path) {
    if (path.empty()) return;
    ShellExecuteW(owner, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

LRESULT CALLBACK OptionsWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<DialogState*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));

    switch (msg) {
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
        return reinterpret_cast<LRESULT>(st && st->bgBrush ? st->bgBrush : GetSysColorBrush(COLOR_BTNFACE));
    }

    case WM_NOTIFY: {
        if (st && lParam != 0) {
            auto* nm = reinterpret_cast<NMHDR*>(lParam);
            if (nm->idFrom == ID_TAB && nm->code == TCN_SELCHANGE) {
                SwitchTab(*st, TabCtrl_GetCurSel(st->tab));
                return 0;
            }
        }
        break;
    }

    case WM_COMMAND: {
        if (!st) break;
        const int id = LOWORD(wParam);
        switch (id) {
        case ID_BTN_RESET:
            PopulateControls(hWnd, OptionsData{});
            return 0;

        case ID_BTN_APPLY:
        case ID_BTN_OK: {
            OptionsData next = ReadControls(hWnd);
            if (!SaveOptionsToIni(next)) {
                MessageBoxW(hWnd, L"Failed to save PicasaMod.ini.", L"PicasaMod Options", MB_ICONERROR | MB_OK);
                return 0;
            }
            const bool restartNeeded = NeedsRestart(st->initial, next);
            st->initial = next;
            st->savedAny = true;
            if (id == ID_BTN_OK) {
                if (restartNeeded) {
                    MessageBoxW(hWnd,
                        L"Settings saved.\n\nOne or more changed options marked with * require restarting Picasa 3 to take effect.",
                        L"PicasaMod Options", MB_ICONINFORMATION | MB_OK);
                }
                DestroyWindow(hWnd);
            } else if (restartNeeded) {
                MessageBoxW(hWnd,
                    L"Settings applied.\n\nOne or more changed options marked with * require restarting Picasa 3 to take effect.",
                    L"PicasaMod Options", MB_ICONINFORMATION | MB_OK);
            }
            return 0;
        }

        case ID_BTN_CANCEL:
        case IDCANCEL:
            DestroyWindow(hWnd);
            return 0;

        case ID_BTN_OPEN_INI:
            OpenShellTarget(hWnd, GetActiveIniPath());
            return 0;

        case ID_BTN_OPEN_LOGS: {
            wchar_t tmp[MAX_PATH] = {};
            if (GetTempPathW(MAX_PATH, tmp) > 0) {
                OpenShellTarget(hWnd, tmp);
            }
            return 0;
        }

        case ID_BTN_OPEN_MODS: {
            std::wstring modsDir = GetExeDirW() + L"\\mods";
            OpenShellTarget(hWnd, modsDir);
            return 0;
        }
        }
        break;
    }

    case WM_CLOSE:
        DestroyWindow(hWnd);
        return 0;

    case WM_DESTROY:
        g_dialogHwnd = nullptr;
        break;
    }

    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

void ShowModOptionsDialog(HWND hOwner) {
    if (g_dialogHwnd && IsWindow(g_dialogHwnd)) {
        SetForegroundWindow(g_dialogHwnd);
        return;
    }

    INITCOMMONCONTROLSEX icc = {};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_TAB_CLASSES | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);

    if (!g_classRegistered) {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = OptionsWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
        wc.lpszClassName = kOptionsWndClass;
        if (RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            g_classRegistered = true;
        } else {
            return;
        }
    }

    DialogState st;
    NONCLIENTMETRICSW ncm = {};
    ncm.cbSize = sizeof(ncm);
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
        st.font = CreateFontIndirectW(&ncm.lfMessageFont);
    }
    st.bgBrush = GetSysColorBrush(COLOR_BTNFACE);

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    const DWORD exStyle = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;
    RECT rc = { 0, 0, 600, 508 };
    AdjustWindowRectEx(&rc, style, FALSE, exStyle);
    const int winW = rc.right - rc.left;
    const int winH = rc.bottom - rc.top;

    int posX = CW_USEDEFAULT;
    int posY = CW_USEDEFAULT;
    if (hOwner && IsWindow(hOwner)) {
        RECT ownerRc = {};
        if (GetWindowRect(hOwner, &ownerRc)) {
            posX = ownerRc.left + ((ownerRc.right - ownerRc.left) - winW) / 2;
            posY = ownerRc.top + ((ownerRc.bottom - ownerRc.top) - winH) / 2;
        }
    }

    st.hwnd = CreateWindowExW(
        exStyle, kOptionsWndClass, L"PicasaMod Options",
        style, posX, posY, winW, winH, hOwner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!st.hwnd) {
        if (st.font) DeleteObject(st.font);
        return;
    }

    g_dialogHwnd = st.hwnd;
    SetWindowLongPtrW(st.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));

    BuildDialogControls(st);
    st.initial = LoadOptionsFromIni();
    PopulateStatus(st.hwnd);
    PopulateControls(st.hwnd, st.initial);
    SwitchTab(st, 0);

    const bool ownerWasEnabled = (hOwner && IsWindow(hOwner) && IsWindowEnabled(hOwner));
    if (ownerWasEnabled) EnableWindow(hOwner, FALSE);

    ShowWindow(st.hwnd, SW_SHOW);
    UpdateWindow(st.hwnd);

    MSG msg = {};
    while (g_dialogHwnd && IsWindow(st.hwnd) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            DestroyWindow(st.hwnd);
            break;
        }
        if (!IsDialogMessageW(st.hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (ownerWasEnabled && IsWindow(hOwner)) {
        EnableWindow(hOwner, TRUE);
        SetForegroundWindow(hOwner);
    }
    if (st.font) {
        DeleteObject(st.font);
    }
    g_dialogHwnd = nullptr;
}

} // namespace

bool InstallModOptionsUi() {
    MH_STATUS st = MH_CreateHookApi(
        L"user32.dll",
        "SetMenu",
        reinterpret_cast<void*>(&Hook_SetMenu),
        reinterpret_cast<void**>(&g_origSetMenu));
    if (st != MH_OK) {
        LogPrintf("ERROR: MH_CreateHookApi(user32.dll!SetMenu) failed: %s", MH_StatusToString(st));
        return false;
    }
    LogVerbosePrintf("ModOptionsUI: hooked user32.dll!SetMenu (Tools menu + Ctrl+Shift+M)");
    return true;
}

void ShutdownModOptionsUi() {
    if (g_getMsgHook) {
        UnhookWindowsHookEx(g_getMsgHook);
        g_getMsgHook = nullptr;
    }
}
