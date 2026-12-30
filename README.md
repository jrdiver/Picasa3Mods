# PicasaVideoMod

Modernizes **Google Picasa 3.9.141.259** (32-bit) via a drop-in `winmm.dll` proxy — without Apple QuickTime and without modifying `Picasa3.exe` or `MovieThumb.exe` on disk.

- **Modern Video Playback & Thumbnails**: Restores `.mp4`, `.mov`, `.m4v`, `.3gp`, `.3g2`, `.m2v`, `.webm`, `.mts`, `.m2ts`, `.flv`, `.ogv`, `.ogg` (including H.264 and H.265/HEVC) via portable 32-bit LAV Filters.
- **Modern MP4 Movie Export**: Routes folder movie export through FFmpeg (H.264, HEVC, or stream copy) with live progress/cancel, trim & rotation support, timestamp preservation, and automatic square-pixel fixing for anamorphic video (e.g. 16:9 DVD rips).
- **Modern RAW Decoding & Lens Corrections**: Replaces Picasa's 2013 `dcraw` with 64-bit out-of-process LibRaw in both `Picasa3.exe` and `PicasaPhotoViewer.exe` — fixing newer `.orf`/`.arw`/`.dng` files, adding `.ori`, `.cr3`, `.rwl`, `.iiq`, `.gpr`, `.fff`, and applying embedded DNG `OpcodeList3`, Sony `.ARW` embedded lens profiles, or optional Lensfun XML lens profiles.
- **`A:` / `B:` Drive Support & Atomic Watch-List Saves**: Patches Picasa's hardcoded `C:`-onward drive enumerator so HDDs, network shares, or `subst` drives mapped to `A:` or `B:` appear in **Folder Manager** / **Add Folder to Picasa**, and replaces `watchedfolders.txt` writes with flush-and-rename atomic saves so crashes cannot truncate watched folders back to **Scan Once**.

## Tested Dependencies

| Component | Tested Version | Arch | License | Notes |
| --- | --- | --- | --- | --- |
| MinHook | `1.3.4` | x86 | BSD-2-Clause | Compile-time hook library (`libMinHook.x86.lib`) |
| LAV Filters | `0.83` | x86 | GPLv2 | Portable zip; must include `LAVFilters.Dependencies.manifest` |
| FFmpeg | `n9.1` (`win64-gpl` static) | x64 | GPLv3 | Runs as a child process, so 64-bit static `ffmpeg.exe` is recommended |
| LibRaw | `0.22.3` | x64 (primary) / x86 (optional fallback) | LGPL 2.1 / CDDL 1.0 | Upstream 64-bit `libraw.dll` runs out-of-process in `mods\raw\x64\`; 32-bit build is optional |
| Lensfun DB | `*.xml` (optional) | N/A | CC-BY-SA 3.0 | Enables distortion/CA/vignetting profiles for `.orf`/`.arw`/`.nef`/`.cr3` |

> **LibRaw x64 Helper vs. x86 Fallback:** The persistent 64-bit helper (`picasa_raw_helper64.exe`) uses the official upstream 64-bit Windows `libraw.dll` directly—no custom LibRaw build required. It automatically trims idle memory after 5 s, exits cleanly after 60 s idle (transparently respawning on demand), and terminates immediately when Picasa closes (Job Object + parent PID watchdog). A 32-bit `mods\raw\libraw.dll` (built via `.\build_libraw.ps1`) is only needed as an optional in-process fallback.
>
> **Release Bundling:** These companion libraries can be bundled in a release zip alongside their license files and upstream source links/offers (per GPL/LGPL/CC-BY-SA terms). All runtime components under `mods\` are optional and fall back cleanly if omitted (system DirectShow, legacy WMV export, or built-in `dcraw`).

## Install

Everything sits cleanly in `winmm.dll` and a single `mods\` folder next to `Picasa3.exe`:

```text
C:\Program Files (x86)\Google\Picasa3\
  winmm.dll
  version.dll             (thin forwarder shim that loads winmm.dll into PicasaPhotoViewer.exe for RAW support)
  mods\
    lav\                  (portable 32-bit LAV Filters + LAVFilters.Dependencies.manifest)
    ffmpeg\ffmpeg.exe     (MP4 movie exporter)
    raw\x64\picasa_raw_helper64.exe  (persistent 64-bit RAW worker, auto-exits when idle or Picasa closes)
    raw\x64\libraw.dll               (upstream 64-bit LibRaw decoder)
    raw\libraw.dll                   (optional 32-bit in-process LibRaw fallback)
    raw\lensfun\*.xml                (optional Lensfun XML profiles)
```

Close Picasa 3 and run PowerShell **as Administrator**:

```powershell
# Auto-detects tools staged under ..\Refernce Material and Tool\
.\install.ps1

# Or pass explicit paths
.\install.ps1 -LavDir "C:\path\to\LAVFilters-x86" `
              -FfmpegPath "C:\path\to\ffmpeg.exe" `
              -LibRaw64Path "C:\path\to\LibRaw-Win64\bin\libraw.dll" `
              -LibRawPath "C:\path\to\libraw-x86.dll" `
              -LensfunDir "C:\path\to\lensfun-db"
```

*(After installing, rescan folders or re-enable video types in Tools → Options → File Types for previously skipped videos, and right-click existing RAW folders → **Refresh Thumbnails** to replace old cached thumbnails.)*

> **Windows Defender note:** Freshly compiled, unsigned 32-bit proxy DLLs named `winmm.dll` occasionally trigger a `Wacatac` `!ml` false positive in Defender. Add an exclusion for `C:\Program Files (x86)\Google\Picasa3\winmm.dll` if blocked.

## Building from Source

Requires **Visual Studio 2026** (or Build Tools) with the **x86 (`Win32`) and x64 C++ toolsets** and Windows 10 SDK.

1. **Build `winmm.dll` (x86), `version.dll` (x86), `smoke_test.exe` (x86), and `picasa_raw_helper64.exe` (x64)**:
   - **Visual Studio:** Open `PicasaVideoMod.sln` and build `Release | Win32` (automatically builds `PicasaRawHelper64` as `Release | x64`).
   - **Command line:** Run `.\build.ps1`.

   Outputs go to `build\winmm.dll`, `build\version.dll`, `build\smoke_test.exe`, and `build\picasa_raw_helper64.exe`.

2. **Optional — Build 32-bit LibRaw fallback** from `..\Refernce Material and Tool\LibRaw-0.22.3-src`:
   ```powershell
   .\build_libraw.ps1
   ```
   Outputs a self-contained `/MT` `libraw.dll` (only depends on `KERNEL32.dll` and `WS2_32.dll`).

## Packaging a Release

To build distributable ZIPs with standalone `install.bat` / `uninstall.bat` scripts, `THIRD_PARTY_NOTICES.txt`, bundled licenses, and `SHA256SUMS.txt`:

```powershell
.\package_release.ps1
```

Outputs to `dist\`:
- `PicasaMod-v<version>.zip` — All-in-One bundle (includes LAV, FFmpeg, LibRaw, and Lensfun XML profiles)
- `PicasaMod-v<version>-core.zip` — Core binaries only (`winmm.dll`, `version.dll`, `picasa_raw_helper64.exe`)
- `SHA256SUMS.txt` — SHA-256 checksums for the ZIPs and compiled binaries

## Configuration

Open the built-in Options dialog from **`Tools` → `PicasaMod Options...`** (or press **`Ctrl+Shift+M`**) to check live library status and adjust RAW, lens correction, and FFmpeg export settings.

Settings are stored in:

```text
%LOCALAPPDATA%\PicasaMod\PicasaMod.ini
```

`[Export]` and `[Raw]` tuning options reload automatically without restarting Picasa (changing `VerboseLog`, `Engine`, `EnableLibRaw`, or `Use64BitHelper` requires a restart).

| Section | Key | Default | Description |
| --- | --- | --- | --- |
| `[General]` | `VerboseLog` | `0` | `1` enables detailed DirectShow graph, FFmpeg command, and RAW/lens timing logs |
| `[Export]` | `Engine` | `ffmpeg` | `ffmpeg` (MP4) or `wmv` (legacy WMV fallback) |
| `[Export]` | `FfmpegPath` | *(blank)* | Explicit path to `ffmpeg.exe` (blank auto-checks `mods\ffmpeg\`, `%LOCALAPPDATA%\PicasaMod\ffmpeg\`, and `PATH`) |
| `[Export]` | `Mode` | `h264` | `h264`, `hevc`, or `copy` (falls back to `h264` if rotated or incompatible with MP4) |
| `[Export]` | `Crf` | `18` | Quality for `h264`/`hevc` (`0`–`51`, lower is better) |
| `[Export]` | `Preset` | `medium` | `libx264`/`libx265` speed preset |
| `[Export]` | `AudioBitrate` | `192k` | AAC bitrate, or `copy` |
| `[Export]` | `SquarePixels` | `1` | Bakes non-square pixel aspect ratios (e.g. anamorphic 16:9 DVD) into square pixels |
| `[Export]` | `MaxHeight` | `0` | Maximum output height (`0` = keep original) |
| `[Export]` | `KeepFileTimestamps` | `1` | Copies source creation/modified timestamps to exported MP4 |
| `[Export]` | `ExtraArgs` | *(blank)* | Extra FFmpeg output args appended before `-f mp4` |
| `[Raw]` | `EnableLibRaw` | `1` | `1` uses `mods\raw\libraw.dll`, `0` uses legacy `dcraw` |
| `[Raw]` | `UseCameraWB` | `1` | `1` = camera As-Shot WB, `0` = auto WB |
| `[Raw]` | `AutoBright` | `0` | `0` preserves dark exposures/night skies; `1` enables dcraw auto brightness |
| `[Raw]` | `HighlightMode` | `0` | `0`=clip (clean neutral whites), `1`=unclip, `2`=blend, `3`–`9`=rebuild |
| `[Raw]` | `FbddNoiseReduction` | `1` | Pre-demosaic NR: `0`=off, `1`=light, `2`=full |
| `[Raw]` | `WaveletDenoise` | `0` | Wavelet denoise threshold (`0`=off; try `100`–`400` for high-ISO grain) |
| `[Raw]` | `DemosaicQuality` | `2` | `0`=linear, `2`=PPG (fast), `3`=AHD, `11`=DHT, `12`=AAHD |
| `[Raw]` | `HalfSize` | `0` | `1` = faster half-size decode, `0` = full resolution |
| `[Raw]` | `PreviewHalfSize` | `1` | `1` = fast half-size decode for thumbnails/edit previews (full-res kept for export/100% zoom) |
| `[Raw]` | `LensCorrection` | `1` | Applies DNG `OpcodeList3` or Lensfun XML profiles from `mods\raw\lensfun\` |
| `[Raw]` | `LensVignetting` | `1` | Linear-light radial vignetting correction |
| `[Raw]` | `LensAutoScale` | `1` | Slightly zooms to remove black borders after distortion correction |
| `[Raw]` | `MatchCameraLook` | `1` | Matches decoded RAW tone curve toward the embedded camera JPEG preview (clamped for night shots) |
| `[Raw]` | `ExposureEV` | `0.0` | Manual exposure bias in EV (`-3.0` to `+3.0`, added on top of DNG/camera baseline EV) |
| `[Raw]` | `Use64BitHelper` | `1` | `1` uses `mods\raw\x64\picasa_raw_helper64.exe`, `0` uses in-process 32-bit `libraw.dll` |
| `[Raw]` | `HelperIdleExitSeconds` | `60` | Idle seconds before the 64-bit helper exits automatically (`0` = keep alive while Picasa runs) |
| `[Raw]` | `HelperMaxConcurrent` | `3` | Max concurrent normal-size RAW decodes inside the 64-bit helper (`1`–`8`; >35 MP RAWs run solo) |

## Logs & Uninstall

Logs are written to:

```text
%TEMP%\PicasaMod_Picasa3_<pid>.log
%TEMP%\PicasaMod_PicasaPhotoViewer_<pid>.log
%TEMP%\PicasaMod_MovieThumb_<pid>.log
%TEMP%\PicasaMod_raw64_<parentPid>.log
```

To uninstall:

```powershell
# Remove winmm.dll and version.dll only (keeps mods\)
.\install.ps1 -Uninstall

# Remove winmm.dll, version.dll, and mods\
.\install.ps1 -Uninstall -RemoveMods
```

## License

This project is licensed under the **GNU General Public License v3.0** — see [LICENSE](LICENSE) for the full text.

If you distribute a release zip bundling optional companion libraries (LAV Filters, FFmpeg, LibRaw, Lensfun DB), include their respective license files and upstream source links/offers as listed in the **Tested Dependencies** table above.
