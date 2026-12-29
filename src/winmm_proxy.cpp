#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "winmm_proxy.h"

namespace {
    HMODULE g_realWinmm = nullptr;
    FARPROC g_winmmProcs[193] = {};

    struct ExportEntry {
        const char* name;
        WORD ordinal;
    };

    const ExportEntry kExports[193] = {
        { nullptr, 2 },
        { "mciExecute", 3 },
        { "CloseDriver", 4 },
        { "DefDriverProc", 5 },
        { "DriverCallback", 6 },
        { "DrvGetModuleHandle", 7 },
        { "GetDriverModuleHandle", 8 },
        { "NotifyCallbackData", 9 },
        { "OpenDriver", 10 },
        { "PlaySound", 11 },
        { "PlaySoundA", 12 },
        { "PlaySoundW", 13 },
        { "SendDriverMessage", 14 },
        { "WOW32DriverCallback", 15 },
        { "WOW32ResolveMultiMediaHandle", 16 },
        { "WOWAppExit", 17 },
        { "aux32Message", 18 },
        { "auxGetDevCapsA", 19 },
        { "auxGetDevCapsW", 20 },
        { "auxGetNumDevs", 21 },
        { "auxGetVolume", 22 },
        { "auxOutMessage", 23 },
        { "auxSetVolume", 24 },
        { "joy32Message", 25 },
        { "joyConfigChanged", 26 },
        { "joyGetDevCapsA", 27 },
        { "joyGetDevCapsW", 28 },
        { "joyGetNumDevs", 29 },
        { "joyGetPos", 30 },
        { "joyGetPosEx", 31 },
        { "joyGetThreshold", 32 },
        { "joyReleaseCapture", 33 },
        { "joySetCapture", 34 },
        { "joySetThreshold", 35 },
        { "mci32Message", 36 },
        { "mciDriverNotify", 37 },
        { "mciDriverYield", 38 },
        { "mciFreeCommandResource", 39 },
        { "mciGetCreatorTask", 40 },
        { "mciGetDeviceIDA", 41 },
        { "mciGetDeviceIDFromElementIDA", 42 },
        { "mciGetDeviceIDFromElementIDW", 43 },
        { "mciGetDeviceIDW", 44 },
        { "mciGetDriverData", 45 },
        { "mciGetErrorStringA", 46 },
        { "mciGetErrorStringW", 47 },
        { "mciGetYieldProc", 48 },
        { "mciLoadCommandResource", 49 },
        { "mciSendCommandA", 50 },
        { "mciSendCommandW", 51 },
        { "mciSendStringA", 52 },
        { "mciSendStringW", 53 },
        { "mciSetDriverData", 54 },
        { "mciSetYieldProc", 55 },
        { "mid32Message", 56 },
        { "midiConnect", 57 },
        { "midiDisconnect", 58 },
        { "midiInAddBuffer", 59 },
        { "midiInClose", 60 },
        { "midiInGetDevCapsA", 61 },
        { "midiInGetDevCapsW", 62 },
        { "midiInGetErrorTextA", 63 },
        { "midiInGetErrorTextW", 64 },
        { "midiInGetID", 65 },
        { "midiInGetNumDevs", 66 },
        { "midiInMessage", 67 },
        { "midiInOpen", 68 },
        { "midiInPrepareHeader", 69 },
        { "midiInReset", 70 },
        { "midiInStart", 71 },
        { "midiInStop", 72 },
        { "midiInUnprepareHeader", 73 },
        { "midiOutCacheDrumPatches", 74 },
        { "midiOutCachePatches", 75 },
        { "midiOutClose", 76 },
        { "midiOutGetDevCapsA", 77 },
        { "midiOutGetDevCapsW", 78 },
        { "midiOutGetErrorTextA", 79 },
        { "midiOutGetErrorTextW", 80 },
        { "midiOutGetID", 81 },
        { "midiOutGetNumDevs", 82 },
        { "midiOutGetVolume", 83 },
        { "midiOutLongMsg", 84 },
        { "midiOutMessage", 85 },
        { "midiOutOpen", 86 },
        { "midiOutPrepareHeader", 87 },
        { "midiOutReset", 88 },
        { "midiOutSetVolume", 89 },
        { "midiOutShortMsg", 90 },
        { "midiOutUnprepareHeader", 91 },
        { "midiStreamClose", 92 },
        { "midiStreamOpen", 93 },
        { "midiStreamOut", 94 },
        { "midiStreamPause", 95 },
        { "midiStreamPosition", 96 },
        { "midiStreamProperty", 97 },
        { "midiStreamRestart", 98 },
        { "midiStreamStop", 99 },
        { "mixerClose", 100 },
        { "mixerGetControlDetailsA", 101 },
        { "mixerGetControlDetailsW", 102 },
        { "mixerGetDevCapsA", 103 },
        { "mixerGetDevCapsW", 104 },
        { "mixerGetID", 105 },
        { "mixerGetLineControlsA", 106 },
        { "mixerGetLineControlsW", 107 },
        { "mixerGetLineInfoA", 108 },
        { "mixerGetLineInfoW", 109 },
        { "mixerGetNumDevs", 110 },
        { "mixerMessage", 111 },
        { "mixerOpen", 112 },
        { "mixerSetControlDetails", 113 },
        { "mmDrvInstall", 114 },
        { "mmGetCurrentTask", 115 },
        { "mmTaskBlock", 116 },
        { "mmTaskCreate", 117 },
        { "mmTaskSignal", 118 },
        { "mmTaskYield", 119 },
        { "mmioAdvance", 120 },
        { "mmioAscend", 121 },
        { "mmioClose", 122 },
        { "mmioCreateChunk", 123 },
        { "mmioDescend", 124 },
        { "mmioFlush", 125 },
        { "mmioGetInfo", 126 },
        { "mmioInstallIOProcA", 127 },
        { "mmioInstallIOProcW", 128 },
        { "mmioOpenA", 129 },
        { "mmioOpenW", 130 },
        { "mmioRead", 131 },
        { "mmioRenameA", 132 },
        { "mmioRenameW", 133 },
        { "mmioSeek", 134 },
        { "mmioSendMessage", 135 },
        { "mmioSetBuffer", 136 },
        { "mmioSetInfo", 137 },
        { "mmioStringToFOURCCA", 138 },
        { "mmioStringToFOURCCW", 139 },
        { "mmioWrite", 140 },
        { "mmsystemGetVersion", 141 },
        { "mod32Message", 142 },
        { "mxd32Message", 143 },
        { "sndPlaySoundA", 144 },
        { "sndPlaySoundW", 145 },
        { "tid32Message", 146 },
        { "timeBeginPeriod", 147 },
        { "timeEndPeriod", 148 },
        { "timeGetDevCaps", 149 },
        { "timeGetSystemTime", 150 },
        { "timeGetTime", 151 },
        { "timeKillEvent", 152 },
        { "timeSetEvent", 153 },
        { "waveInAddBuffer", 154 },
        { "waveInClose", 155 },
        { "waveInGetDevCapsA", 156 },
        { "waveInGetDevCapsW", 157 },
        { "waveInGetErrorTextA", 158 },
        { "waveInGetErrorTextW", 159 },
        { "waveInGetID", 160 },
        { "waveInGetNumDevs", 161 },
        { "waveInGetPosition", 162 },
        { "waveInMessage", 163 },
        { "waveInOpen", 164 },
        { "waveInPrepareHeader", 165 },
        { "waveInReset", 166 },
        { "waveInStart", 167 },
        { "waveInStop", 168 },
        { "waveInUnprepareHeader", 169 },
        { "waveOutBreakLoop", 170 },
        { "waveOutClose", 171 },
        { "waveOutGetDevCapsA", 172 },
        { "waveOutGetDevCapsW", 173 },
        { "waveOutGetErrorTextA", 174 },
        { "waveOutGetErrorTextW", 175 },
        { "waveOutGetID", 176 },
        { "waveOutGetNumDevs", 177 },
        { "waveOutGetPitch", 178 },
        { "waveOutGetPlaybackRate", 179 },
        { "waveOutGetPosition", 180 },
        { "waveOutGetVolume", 181 },
        { "waveOutMessage", 182 },
        { "waveOutOpen", 183 },
        { "waveOutPause", 184 },
        { "waveOutPrepareHeader", 185 },
        { "waveOutReset", 186 },
        { "waveOutRestart", 187 },
        { "waveOutSetPitch", 188 },
        { "waveOutSetPlaybackRate", 189 },
        { "waveOutSetVolume", 190 },
        { "waveOutUnprepareHeader", 191 },
        { "waveOutWrite", 192 },
        { "wid32Message", 193 },
        { "wod32Message", 194 },
    };
} // namespace

bool WinmmProxy_Init() {
    if (g_realWinmm) return true;
    wchar_t sysDir[MAX_PATH] = {};
    UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH - 12) return false;
    wcscat_s(sysDir, L"\\winmm.dll");
    g_realWinmm = LoadLibraryW(sysDir);
    if (!g_realWinmm) return false;
    for (size_t i = 0; i < 193; ++i) {
        FARPROC proc = nullptr;
        if (kExports[i].name) {
            proc = GetProcAddress(g_realWinmm, kExports[i].name);
        }
        if (!proc) {
            proc = GetProcAddress(g_realWinmm, MAKEINTRESOURCEA(kExports[i].ordinal));
        }
        g_winmmProcs[i] = proc;
    }
    return true;
}

void WinmmProxy_Shutdown() {
    if (g_realWinmm) {
        FreeLibrary(g_realWinmm);
        g_realWinmm = nullptr;
    }
}

extern "C" __declspec(naked) void Proxy_Ordinal_2() { __asm { jmp dword ptr [g_winmmProcs + 0] } }
extern "C" __declspec(naked) void Proxy_mciExecute() { __asm { jmp dword ptr [g_winmmProcs + 4] } }
extern "C" __declspec(naked) void Proxy_CloseDriver() { __asm { jmp dword ptr [g_winmmProcs + 8] } }
extern "C" __declspec(naked) void Proxy_DefDriverProc() { __asm { jmp dword ptr [g_winmmProcs + 12] } }
extern "C" __declspec(naked) void Proxy_DriverCallback() { __asm { jmp dword ptr [g_winmmProcs + 16] } }
extern "C" __declspec(naked) void Proxy_DrvGetModuleHandle() { __asm { jmp dword ptr [g_winmmProcs + 20] } }
extern "C" __declspec(naked) void Proxy_GetDriverModuleHandle() { __asm { jmp dword ptr [g_winmmProcs + 24] } }
extern "C" __declspec(naked) void Proxy_NotifyCallbackData() { __asm { jmp dword ptr [g_winmmProcs + 28] } }
extern "C" __declspec(naked) void Proxy_OpenDriver() { __asm { jmp dword ptr [g_winmmProcs + 32] } }
extern "C" __declspec(naked) void Proxy_PlaySound() { __asm { jmp dword ptr [g_winmmProcs + 36] } }
extern "C" __declspec(naked) void Proxy_PlaySoundA() { __asm { jmp dword ptr [g_winmmProcs + 40] } }
extern "C" __declspec(naked) void Proxy_PlaySoundW() { __asm { jmp dword ptr [g_winmmProcs + 44] } }
extern "C" __declspec(naked) void Proxy_SendDriverMessage() { __asm { jmp dword ptr [g_winmmProcs + 48] } }
extern "C" __declspec(naked) void Proxy_WOW32DriverCallback() { __asm { jmp dword ptr [g_winmmProcs + 52] } }
extern "C" __declspec(naked) void Proxy_WOW32ResolveMultiMediaHandle() { __asm { jmp dword ptr [g_winmmProcs + 56] } }
extern "C" __declspec(naked) void Proxy_WOWAppExit() { __asm { jmp dword ptr [g_winmmProcs + 60] } }
extern "C" __declspec(naked) void Proxy_aux32Message() { __asm { jmp dword ptr [g_winmmProcs + 64] } }
extern "C" __declspec(naked) void Proxy_auxGetDevCapsA() { __asm { jmp dword ptr [g_winmmProcs + 68] } }
extern "C" __declspec(naked) void Proxy_auxGetDevCapsW() { __asm { jmp dword ptr [g_winmmProcs + 72] } }
extern "C" __declspec(naked) void Proxy_auxGetNumDevs() { __asm { jmp dword ptr [g_winmmProcs + 76] } }
extern "C" __declspec(naked) void Proxy_auxGetVolume() { __asm { jmp dword ptr [g_winmmProcs + 80] } }
extern "C" __declspec(naked) void Proxy_auxOutMessage() { __asm { jmp dword ptr [g_winmmProcs + 84] } }
extern "C" __declspec(naked) void Proxy_auxSetVolume() { __asm { jmp dword ptr [g_winmmProcs + 88] } }
extern "C" __declspec(naked) void Proxy_joy32Message() { __asm { jmp dword ptr [g_winmmProcs + 92] } }
extern "C" __declspec(naked) void Proxy_joyConfigChanged() { __asm { jmp dword ptr [g_winmmProcs + 96] } }
extern "C" __declspec(naked) void Proxy_joyGetDevCapsA() { __asm { jmp dword ptr [g_winmmProcs + 100] } }
extern "C" __declspec(naked) void Proxy_joyGetDevCapsW() { __asm { jmp dword ptr [g_winmmProcs + 104] } }
extern "C" __declspec(naked) void Proxy_joyGetNumDevs() { __asm { jmp dword ptr [g_winmmProcs + 108] } }
extern "C" __declspec(naked) void Proxy_joyGetPos() { __asm { jmp dword ptr [g_winmmProcs + 112] } }
extern "C" __declspec(naked) void Proxy_joyGetPosEx() { __asm { jmp dword ptr [g_winmmProcs + 116] } }
extern "C" __declspec(naked) void Proxy_joyGetThreshold() { __asm { jmp dword ptr [g_winmmProcs + 120] } }
extern "C" __declspec(naked) void Proxy_joyReleaseCapture() { __asm { jmp dword ptr [g_winmmProcs + 124] } }
extern "C" __declspec(naked) void Proxy_joySetCapture() { __asm { jmp dword ptr [g_winmmProcs + 128] } }
extern "C" __declspec(naked) void Proxy_joySetThreshold() { __asm { jmp dword ptr [g_winmmProcs + 132] } }
extern "C" __declspec(naked) void Proxy_mci32Message() { __asm { jmp dword ptr [g_winmmProcs + 136] } }
extern "C" __declspec(naked) void Proxy_mciDriverNotify() { __asm { jmp dword ptr [g_winmmProcs + 140] } }
extern "C" __declspec(naked) void Proxy_mciDriverYield() { __asm { jmp dword ptr [g_winmmProcs + 144] } }
extern "C" __declspec(naked) void Proxy_mciFreeCommandResource() { __asm { jmp dword ptr [g_winmmProcs + 148] } }
extern "C" __declspec(naked) void Proxy_mciGetCreatorTask() { __asm { jmp dword ptr [g_winmmProcs + 152] } }
extern "C" __declspec(naked) void Proxy_mciGetDeviceIDA() { __asm { jmp dword ptr [g_winmmProcs + 156] } }
extern "C" __declspec(naked) void Proxy_mciGetDeviceIDFromElementIDA() { __asm { jmp dword ptr [g_winmmProcs + 160] } }
extern "C" __declspec(naked) void Proxy_mciGetDeviceIDFromElementIDW() { __asm { jmp dword ptr [g_winmmProcs + 164] } }
extern "C" __declspec(naked) void Proxy_mciGetDeviceIDW() { __asm { jmp dword ptr [g_winmmProcs + 168] } }
extern "C" __declspec(naked) void Proxy_mciGetDriverData() { __asm { jmp dword ptr [g_winmmProcs + 172] } }
extern "C" __declspec(naked) void Proxy_mciGetErrorStringA() { __asm { jmp dword ptr [g_winmmProcs + 176] } }
extern "C" __declspec(naked) void Proxy_mciGetErrorStringW() { __asm { jmp dword ptr [g_winmmProcs + 180] } }
extern "C" __declspec(naked) void Proxy_mciGetYieldProc() { __asm { jmp dword ptr [g_winmmProcs + 184] } }
extern "C" __declspec(naked) void Proxy_mciLoadCommandResource() { __asm { jmp dword ptr [g_winmmProcs + 188] } }
extern "C" __declspec(naked) void Proxy_mciSendCommandA() { __asm { jmp dword ptr [g_winmmProcs + 192] } }
extern "C" __declspec(naked) void Proxy_mciSendCommandW() { __asm { jmp dword ptr [g_winmmProcs + 196] } }
extern "C" __declspec(naked) void Proxy_mciSendStringA() { __asm { jmp dword ptr [g_winmmProcs + 200] } }
extern "C" __declspec(naked) void Proxy_mciSendStringW() { __asm { jmp dword ptr [g_winmmProcs + 204] } }
extern "C" __declspec(naked) void Proxy_mciSetDriverData() { __asm { jmp dword ptr [g_winmmProcs + 208] } }
extern "C" __declspec(naked) void Proxy_mciSetYieldProc() { __asm { jmp dword ptr [g_winmmProcs + 212] } }
extern "C" __declspec(naked) void Proxy_mid32Message() { __asm { jmp dword ptr [g_winmmProcs + 216] } }
extern "C" __declspec(naked) void Proxy_midiConnect() { __asm { jmp dword ptr [g_winmmProcs + 220] } }
extern "C" __declspec(naked) void Proxy_midiDisconnect() { __asm { jmp dword ptr [g_winmmProcs + 224] } }
extern "C" __declspec(naked) void Proxy_midiInAddBuffer() { __asm { jmp dword ptr [g_winmmProcs + 228] } }
extern "C" __declspec(naked) void Proxy_midiInClose() { __asm { jmp dword ptr [g_winmmProcs + 232] } }
extern "C" __declspec(naked) void Proxy_midiInGetDevCapsA() { __asm { jmp dword ptr [g_winmmProcs + 236] } }
extern "C" __declspec(naked) void Proxy_midiInGetDevCapsW() { __asm { jmp dword ptr [g_winmmProcs + 240] } }
extern "C" __declspec(naked) void Proxy_midiInGetErrorTextA() { __asm { jmp dword ptr [g_winmmProcs + 244] } }
extern "C" __declspec(naked) void Proxy_midiInGetErrorTextW() { __asm { jmp dword ptr [g_winmmProcs + 248] } }
extern "C" __declspec(naked) void Proxy_midiInGetID() { __asm { jmp dword ptr [g_winmmProcs + 252] } }
extern "C" __declspec(naked) void Proxy_midiInGetNumDevs() { __asm { jmp dword ptr [g_winmmProcs + 256] } }
extern "C" __declspec(naked) void Proxy_midiInMessage() { __asm { jmp dword ptr [g_winmmProcs + 260] } }
extern "C" __declspec(naked) void Proxy_midiInOpen() { __asm { jmp dword ptr [g_winmmProcs + 264] } }
extern "C" __declspec(naked) void Proxy_midiInPrepareHeader() { __asm { jmp dword ptr [g_winmmProcs + 268] } }
extern "C" __declspec(naked) void Proxy_midiInReset() { __asm { jmp dword ptr [g_winmmProcs + 272] } }
extern "C" __declspec(naked) void Proxy_midiInStart() { __asm { jmp dword ptr [g_winmmProcs + 276] } }
extern "C" __declspec(naked) void Proxy_midiInStop() { __asm { jmp dword ptr [g_winmmProcs + 280] } }
extern "C" __declspec(naked) void Proxy_midiInUnprepareHeader() { __asm { jmp dword ptr [g_winmmProcs + 284] } }
extern "C" __declspec(naked) void Proxy_midiOutCacheDrumPatches() { __asm { jmp dword ptr [g_winmmProcs + 288] } }
extern "C" __declspec(naked) void Proxy_midiOutCachePatches() { __asm { jmp dword ptr [g_winmmProcs + 292] } }
extern "C" __declspec(naked) void Proxy_midiOutClose() { __asm { jmp dword ptr [g_winmmProcs + 296] } }
extern "C" __declspec(naked) void Proxy_midiOutGetDevCapsA() { __asm { jmp dword ptr [g_winmmProcs + 300] } }
extern "C" __declspec(naked) void Proxy_midiOutGetDevCapsW() { __asm { jmp dword ptr [g_winmmProcs + 304] } }
extern "C" __declspec(naked) void Proxy_midiOutGetErrorTextA() { __asm { jmp dword ptr [g_winmmProcs + 308] } }
extern "C" __declspec(naked) void Proxy_midiOutGetErrorTextW() { __asm { jmp dword ptr [g_winmmProcs + 312] } }
extern "C" __declspec(naked) void Proxy_midiOutGetID() { __asm { jmp dword ptr [g_winmmProcs + 316] } }
extern "C" __declspec(naked) void Proxy_midiOutGetNumDevs() { __asm { jmp dword ptr [g_winmmProcs + 320] } }
extern "C" __declspec(naked) void Proxy_midiOutGetVolume() { __asm { jmp dword ptr [g_winmmProcs + 324] } }
extern "C" __declspec(naked) void Proxy_midiOutLongMsg() { __asm { jmp dword ptr [g_winmmProcs + 328] } }
extern "C" __declspec(naked) void Proxy_midiOutMessage() { __asm { jmp dword ptr [g_winmmProcs + 332] } }
extern "C" __declspec(naked) void Proxy_midiOutOpen() { __asm { jmp dword ptr [g_winmmProcs + 336] } }
extern "C" __declspec(naked) void Proxy_midiOutPrepareHeader() { __asm { jmp dword ptr [g_winmmProcs + 340] } }
extern "C" __declspec(naked) void Proxy_midiOutReset() { __asm { jmp dword ptr [g_winmmProcs + 344] } }
extern "C" __declspec(naked) void Proxy_midiOutSetVolume() { __asm { jmp dword ptr [g_winmmProcs + 348] } }
extern "C" __declspec(naked) void Proxy_midiOutShortMsg() { __asm { jmp dword ptr [g_winmmProcs + 352] } }
extern "C" __declspec(naked) void Proxy_midiOutUnprepareHeader() { __asm { jmp dword ptr [g_winmmProcs + 356] } }
extern "C" __declspec(naked) void Proxy_midiStreamClose() { __asm { jmp dword ptr [g_winmmProcs + 360] } }
extern "C" __declspec(naked) void Proxy_midiStreamOpen() { __asm { jmp dword ptr [g_winmmProcs + 364] } }
extern "C" __declspec(naked) void Proxy_midiStreamOut() { __asm { jmp dword ptr [g_winmmProcs + 368] } }
extern "C" __declspec(naked) void Proxy_midiStreamPause() { __asm { jmp dword ptr [g_winmmProcs + 372] } }
extern "C" __declspec(naked) void Proxy_midiStreamPosition() { __asm { jmp dword ptr [g_winmmProcs + 376] } }
extern "C" __declspec(naked) void Proxy_midiStreamProperty() { __asm { jmp dword ptr [g_winmmProcs + 380] } }
extern "C" __declspec(naked) void Proxy_midiStreamRestart() { __asm { jmp dword ptr [g_winmmProcs + 384] } }
extern "C" __declspec(naked) void Proxy_midiStreamStop() { __asm { jmp dword ptr [g_winmmProcs + 388] } }
extern "C" __declspec(naked) void Proxy_mixerClose() { __asm { jmp dword ptr [g_winmmProcs + 392] } }
extern "C" __declspec(naked) void Proxy_mixerGetControlDetailsA() { __asm { jmp dword ptr [g_winmmProcs + 396] } }
extern "C" __declspec(naked) void Proxy_mixerGetControlDetailsW() { __asm { jmp dword ptr [g_winmmProcs + 400] } }
extern "C" __declspec(naked) void Proxy_mixerGetDevCapsA() { __asm { jmp dword ptr [g_winmmProcs + 404] } }
extern "C" __declspec(naked) void Proxy_mixerGetDevCapsW() { __asm { jmp dword ptr [g_winmmProcs + 408] } }
extern "C" __declspec(naked) void Proxy_mixerGetID() { __asm { jmp dword ptr [g_winmmProcs + 412] } }
extern "C" __declspec(naked) void Proxy_mixerGetLineControlsA() { __asm { jmp dword ptr [g_winmmProcs + 416] } }
extern "C" __declspec(naked) void Proxy_mixerGetLineControlsW() { __asm { jmp dword ptr [g_winmmProcs + 420] } }
extern "C" __declspec(naked) void Proxy_mixerGetLineInfoA() { __asm { jmp dword ptr [g_winmmProcs + 424] } }
extern "C" __declspec(naked) void Proxy_mixerGetLineInfoW() { __asm { jmp dword ptr [g_winmmProcs + 428] } }
extern "C" __declspec(naked) void Proxy_mixerGetNumDevs() { __asm { jmp dword ptr [g_winmmProcs + 432] } }
extern "C" __declspec(naked) void Proxy_mixerMessage() { __asm { jmp dword ptr [g_winmmProcs + 436] } }
extern "C" __declspec(naked) void Proxy_mixerOpen() { __asm { jmp dword ptr [g_winmmProcs + 440] } }
extern "C" __declspec(naked) void Proxy_mixerSetControlDetails() { __asm { jmp dword ptr [g_winmmProcs + 444] } }
extern "C" __declspec(naked) void Proxy_mmDrvInstall() { __asm { jmp dword ptr [g_winmmProcs + 448] } }
extern "C" __declspec(naked) void Proxy_mmGetCurrentTask() { __asm { jmp dword ptr [g_winmmProcs + 452] } }
extern "C" __declspec(naked) void Proxy_mmTaskBlock() { __asm { jmp dword ptr [g_winmmProcs + 456] } }
extern "C" __declspec(naked) void Proxy_mmTaskCreate() { __asm { jmp dword ptr [g_winmmProcs + 460] } }
extern "C" __declspec(naked) void Proxy_mmTaskSignal() { __asm { jmp dword ptr [g_winmmProcs + 464] } }
extern "C" __declspec(naked) void Proxy_mmTaskYield() { __asm { jmp dword ptr [g_winmmProcs + 468] } }
extern "C" __declspec(naked) void Proxy_mmioAdvance() { __asm { jmp dword ptr [g_winmmProcs + 472] } }
extern "C" __declspec(naked) void Proxy_mmioAscend() { __asm { jmp dword ptr [g_winmmProcs + 476] } }
extern "C" __declspec(naked) void Proxy_mmioClose() { __asm { jmp dword ptr [g_winmmProcs + 480] } }
extern "C" __declspec(naked) void Proxy_mmioCreateChunk() { __asm { jmp dword ptr [g_winmmProcs + 484] } }
extern "C" __declspec(naked) void Proxy_mmioDescend() { __asm { jmp dword ptr [g_winmmProcs + 488] } }
extern "C" __declspec(naked) void Proxy_mmioFlush() { __asm { jmp dword ptr [g_winmmProcs + 492] } }
extern "C" __declspec(naked) void Proxy_mmioGetInfo() { __asm { jmp dword ptr [g_winmmProcs + 496] } }
extern "C" __declspec(naked) void Proxy_mmioInstallIOProcA() { __asm { jmp dword ptr [g_winmmProcs + 500] } }
extern "C" __declspec(naked) void Proxy_mmioInstallIOProcW() { __asm { jmp dword ptr [g_winmmProcs + 504] } }
extern "C" __declspec(naked) void Proxy_mmioOpenA() { __asm { jmp dword ptr [g_winmmProcs + 508] } }
extern "C" __declspec(naked) void Proxy_mmioOpenW() { __asm { jmp dword ptr [g_winmmProcs + 512] } }
extern "C" __declspec(naked) void Proxy_mmioRead() { __asm { jmp dword ptr [g_winmmProcs + 516] } }
extern "C" __declspec(naked) void Proxy_mmioRenameA() { __asm { jmp dword ptr [g_winmmProcs + 520] } }
extern "C" __declspec(naked) void Proxy_mmioRenameW() { __asm { jmp dword ptr [g_winmmProcs + 524] } }
extern "C" __declspec(naked) void Proxy_mmioSeek() { __asm { jmp dword ptr [g_winmmProcs + 528] } }
extern "C" __declspec(naked) void Proxy_mmioSendMessage() { __asm { jmp dword ptr [g_winmmProcs + 532] } }
extern "C" __declspec(naked) void Proxy_mmioSetBuffer() { __asm { jmp dword ptr [g_winmmProcs + 536] } }
extern "C" __declspec(naked) void Proxy_mmioSetInfo() { __asm { jmp dword ptr [g_winmmProcs + 540] } }
extern "C" __declspec(naked) void Proxy_mmioStringToFOURCCA() { __asm { jmp dword ptr [g_winmmProcs + 544] } }
extern "C" __declspec(naked) void Proxy_mmioStringToFOURCCW() { __asm { jmp dword ptr [g_winmmProcs + 548] } }
extern "C" __declspec(naked) void Proxy_mmioWrite() { __asm { jmp dword ptr [g_winmmProcs + 552] } }
extern "C" __declspec(naked) void Proxy_mmsystemGetVersion() { __asm { jmp dword ptr [g_winmmProcs + 556] } }
extern "C" __declspec(naked) void Proxy_mod32Message() { __asm { jmp dword ptr [g_winmmProcs + 560] } }
extern "C" __declspec(naked) void Proxy_mxd32Message() { __asm { jmp dword ptr [g_winmmProcs + 564] } }
extern "C" __declspec(naked) void Proxy_sndPlaySoundA() { __asm { jmp dword ptr [g_winmmProcs + 568] } }
extern "C" __declspec(naked) void Proxy_sndPlaySoundW() { __asm { jmp dword ptr [g_winmmProcs + 572] } }
extern "C" __declspec(naked) void Proxy_tid32Message() { __asm { jmp dword ptr [g_winmmProcs + 576] } }
extern "C" __declspec(naked) void Proxy_timeBeginPeriod() { __asm { jmp dword ptr [g_winmmProcs + 580] } }
extern "C" __declspec(naked) void Proxy_timeEndPeriod() { __asm { jmp dword ptr [g_winmmProcs + 584] } }
extern "C" __declspec(naked) void Proxy_timeGetDevCaps() { __asm { jmp dword ptr [g_winmmProcs + 588] } }
extern "C" __declspec(naked) void Proxy_timeGetSystemTime() { __asm { jmp dword ptr [g_winmmProcs + 592] } }
extern "C" __declspec(naked) void Proxy_timeGetTime() { __asm { jmp dword ptr [g_winmmProcs + 596] } }
extern "C" __declspec(naked) void Proxy_timeKillEvent() { __asm { jmp dword ptr [g_winmmProcs + 600] } }
extern "C" __declspec(naked) void Proxy_timeSetEvent() { __asm { jmp dword ptr [g_winmmProcs + 604] } }
extern "C" __declspec(naked) void Proxy_waveInAddBuffer() { __asm { jmp dword ptr [g_winmmProcs + 608] } }
extern "C" __declspec(naked) void Proxy_waveInClose() { __asm { jmp dword ptr [g_winmmProcs + 612] } }
extern "C" __declspec(naked) void Proxy_waveInGetDevCapsA() { __asm { jmp dword ptr [g_winmmProcs + 616] } }
extern "C" __declspec(naked) void Proxy_waveInGetDevCapsW() { __asm { jmp dword ptr [g_winmmProcs + 620] } }
extern "C" __declspec(naked) void Proxy_waveInGetErrorTextA() { __asm { jmp dword ptr [g_winmmProcs + 624] } }
extern "C" __declspec(naked) void Proxy_waveInGetErrorTextW() { __asm { jmp dword ptr [g_winmmProcs + 628] } }
extern "C" __declspec(naked) void Proxy_waveInGetID() { __asm { jmp dword ptr [g_winmmProcs + 632] } }
extern "C" __declspec(naked) void Proxy_waveInGetNumDevs() { __asm { jmp dword ptr [g_winmmProcs + 636] } }
extern "C" __declspec(naked) void Proxy_waveInGetPosition() { __asm { jmp dword ptr [g_winmmProcs + 640] } }
extern "C" __declspec(naked) void Proxy_waveInMessage() { __asm { jmp dword ptr [g_winmmProcs + 644] } }
extern "C" __declspec(naked) void Proxy_waveInOpen() { __asm { jmp dword ptr [g_winmmProcs + 648] } }
extern "C" __declspec(naked) void Proxy_waveInPrepareHeader() { __asm { jmp dword ptr [g_winmmProcs + 652] } }
extern "C" __declspec(naked) void Proxy_waveInReset() { __asm { jmp dword ptr [g_winmmProcs + 656] } }
extern "C" __declspec(naked) void Proxy_waveInStart() { __asm { jmp dword ptr [g_winmmProcs + 660] } }
extern "C" __declspec(naked) void Proxy_waveInStop() { __asm { jmp dword ptr [g_winmmProcs + 664] } }
extern "C" __declspec(naked) void Proxy_waveInUnprepareHeader() { __asm { jmp dword ptr [g_winmmProcs + 668] } }
extern "C" __declspec(naked) void Proxy_waveOutBreakLoop() { __asm { jmp dword ptr [g_winmmProcs + 672] } }
extern "C" __declspec(naked) void Proxy_waveOutClose() { __asm { jmp dword ptr [g_winmmProcs + 676] } }
extern "C" __declspec(naked) void Proxy_waveOutGetDevCapsA() { __asm { jmp dword ptr [g_winmmProcs + 680] } }
extern "C" __declspec(naked) void Proxy_waveOutGetDevCapsW() { __asm { jmp dword ptr [g_winmmProcs + 684] } }
extern "C" __declspec(naked) void Proxy_waveOutGetErrorTextA() { __asm { jmp dword ptr [g_winmmProcs + 688] } }
extern "C" __declspec(naked) void Proxy_waveOutGetErrorTextW() { __asm { jmp dword ptr [g_winmmProcs + 692] } }
extern "C" __declspec(naked) void Proxy_waveOutGetID() { __asm { jmp dword ptr [g_winmmProcs + 696] } }
extern "C" __declspec(naked) void Proxy_waveOutGetNumDevs() { __asm { jmp dword ptr [g_winmmProcs + 700] } }
extern "C" __declspec(naked) void Proxy_waveOutGetPitch() { __asm { jmp dword ptr [g_winmmProcs + 704] } }
extern "C" __declspec(naked) void Proxy_waveOutGetPlaybackRate() { __asm { jmp dword ptr [g_winmmProcs + 708] } }
extern "C" __declspec(naked) void Proxy_waveOutGetPosition() { __asm { jmp dword ptr [g_winmmProcs + 712] } }
extern "C" __declspec(naked) void Proxy_waveOutGetVolume() { __asm { jmp dword ptr [g_winmmProcs + 716] } }
extern "C" __declspec(naked) void Proxy_waveOutMessage() { __asm { jmp dword ptr [g_winmmProcs + 720] } }
extern "C" __declspec(naked) void Proxy_waveOutOpen() { __asm { jmp dword ptr [g_winmmProcs + 724] } }
extern "C" __declspec(naked) void Proxy_waveOutPause() { __asm { jmp dword ptr [g_winmmProcs + 728] } }
extern "C" __declspec(naked) void Proxy_waveOutPrepareHeader() { __asm { jmp dword ptr [g_winmmProcs + 732] } }
extern "C" __declspec(naked) void Proxy_waveOutReset() { __asm { jmp dword ptr [g_winmmProcs + 736] } }
extern "C" __declspec(naked) void Proxy_waveOutRestart() { __asm { jmp dword ptr [g_winmmProcs + 740] } }
extern "C" __declspec(naked) void Proxy_waveOutSetPitch() { __asm { jmp dword ptr [g_winmmProcs + 744] } }
extern "C" __declspec(naked) void Proxy_waveOutSetPlaybackRate() { __asm { jmp dword ptr [g_winmmProcs + 748] } }
extern "C" __declspec(naked) void Proxy_waveOutSetVolume() { __asm { jmp dword ptr [g_winmmProcs + 752] } }
extern "C" __declspec(naked) void Proxy_waveOutUnprepareHeader() { __asm { jmp dword ptr [g_winmmProcs + 756] } }
extern "C" __declspec(naked) void Proxy_waveOutWrite() { __asm { jmp dword ptr [g_winmmProcs + 760] } }
extern "C" __declspec(naked) void Proxy_wid32Message() { __asm { jmp dword ptr [g_winmmProcs + 764] } }
extern "C" __declspec(naked) void Proxy_wod32Message() { __asm { jmp dword ptr [g_winmmProcs + 768] } }
