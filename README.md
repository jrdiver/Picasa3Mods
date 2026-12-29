# PicasaVideoMod (Approach 1: DirectShow + LAV Filters)

Restores modern video support (`.mp4`, `.mov`, `.m4v`, `.3gp`, `.3g2`, `.m2v`, `.webm`, `.mts`, `.m2ts`, `.flv`, `.ogv`, `.ogg`, plus existing `.avi`/`.mkv`/`.wmv`/`.mpg`) in **Picasa 3.9.141.259** without Apple QuickTime and without modifying `Picasa3.exe` or `MovieThumb.exe` on disk.

## How It Works
- Deploys as a 32-bit **`winmm.dll` proxy** next to `Picasa3.exe` and `MovieThumb.exe` (both executables import `WINMM.dll`). All 193 exports from `SysWOW64\winmm.dll` are forwarded cleanly (including ordinal `2` NONAME).
- In **`Picasa3.exe`**: uses MinHook to patch 5 verified internal RVAs (checked against exact 8-byte fingerprints before hooking):
  1. `HasMp4DirectShow` (`0x00A4CC00`) -> returns `true`
  2. `RegisterExtension` (`0x004FA590`) -> registers extra video extensions under DirectShow's movie type alongside `.mkv`
  3. `UnregisterExtension` (`0x004FA8B0`) -> blocks unregistering those video extensions when QuickTime is absent
  4. `RegisterExtTable` (`0x00512D80`) -> appends extra movie extensions to the scanner table
  5. `ytString_AppendCStr` (`0x00985AF0`) -> appends extra extensions to Picasa's movie file filter string
  QuickTime checks are left untouched so `qtsupport.dll` is never loaded.
- In **both `Picasa3.exe` and `MovieThumb.exe`**: hooks `ole32.dll!CoCreateInstance` -> `IGraphBuilder::RenderFile`, `Render`, `AddSourceFilter`, `IMediaControl::Run`, `IMediaEvent::GetEvent`, and `ICaptureGraphBuilder2::RenderStream` to lazily load **portable 32-bit LAV Filters** from `<Picasa3>\mods\lav\` (legacy fallback: `<Picasa3>\lav\`) if present, or fall back cleanly to system-registered DirectShow / LAV Filters.
- **FFmpeg MP4 Movie Export**: when `ffmpeg.exe` is available and `Engine=ffmpeg` (default), Picasa's folder movie export is redirected through `ffmpeg.exe` (`0x00467090` / `0x00555910`) to produce modern `.mp4` files with live progress/cancel, trim support, rotation handling, and automatic square-pixel fixing for anamorphic videos (e.g. 16:9 DVD rips). If `ffmpeg.exe` is not found or `Engine=wmv`, PicasaVideoMod leaves the legacy WMV export path active (with the `0x00467AEB` hang-fix patch still applied).
- **LibRaw Modern RAW Decoding**: when `mods\raw\libraw.dll` (32-bit x86 LibRaw 0.22.3) is present and `EnableLibRaw=1`, Picasa's single RAW entry point (`0x008CFEB0`) is routed through LibRaw instead of Picasa's 2013 `dcraw v9.19`, fixing corrupted Olympus/OM `.ORF` decoding and adding modern RAW extensions (`.ori`, `.cr3`, `.rwl`, `.iiq`, `.gpr`, `.fff`). Native EXIF/XMP/GPS metadata parsing is preserved for TIFF-based RAWs.

## Build
Requires Visual Studio 2026 (or Build Tools) with the **x86 C++ toolset** and Windows SDK 10.
```powershell
.\build.ps1
```
Outputs:
- `build\winmm.dll` (32-bit proxy DLL, statically linked CRT `/MT`)
- `build\smoke_test.exe` (32-bit verification harness)

## Install
Run PowerShell **as Administrator** (since `C:\Program Files (x86)\Google\Picasa3` is protected):
```powershell
# Option A: Portable 32-bit LAV Filters (no system registry changes)
.\install.ps1 -LavDir "C:\path\to\extracted\LAVFilters-x86"

# Option B: System-installed 32-bit LAV Filters
.\install.ps1

# Option C: Also install ffmpeg.exe for modern MP4 movie export
.\install.ps1 -FfmpegPath "C:\path\to\ffmpeg.exe"
```
### Install Layout
Everything stays neatly grouped so only `winmm.dll` and a single `mods\` folder are added to `C:\Program Files (x86)\Google\Picasa3\`:
```
C:\Program Files (x86)\Google\Picasa3\
  winmm.dll
  mods\
    lav\                  (portable 32-bit LAV Filters)
    ffmpeg\ffmpeg.exe     (modern MP4 movie exporter)
    raw\libraw.dll        (32-bit LibRaw 0.22.3 RAW decoder)
    raw\lensfun\*.xml     (optional Lensfun lens correction profiles)
```
*(Legacy root `lav\` and `ffmpeg\` folders are still recognized as fallback and automatically cleaned up when `install.ps1` deploys into `mods\`.)*

Get the **32-bit (`x86`)** release of **LAV Filters** from GitHub (`Nevcairiel/LAVFilters/releases`):
- For Option A, download `LAVFilters-<ver>-x86.zip`, extract it, and pass the folder containing `LAVSplitter.ax`, `LAVVideo.ax`, `LAVAudio.ax`, `LAVFilters.Dependencies.manifest`, and the FFmpeg `*.dll` files. If copying manually into `C:\Program Files (x86)\Google\Picasa3\mods\lav\`, make sure to include `LAVFilters.Dependencies.manifest` (required by Windows SxS; omitting it causes `err=14001`).
- For Option B, run the LAV Filters installer and make sure the **x86** filters are enabled.

### FFmpeg Export Setup
`PicasaVideoMod` automatically searches for `ffmpeg.exe` in:
1. `FfmpegPath` in `PicasaVideoMod.ini` (if set)
2. `C:\Program Files (x86)\Google\Picasa3\mods\ffmpeg\ffmpeg.exe`
3. `C:\Program Files (x86)\Google\Picasa3\ffmpeg\ffmpeg.exe` (legacy)
4. `C:\Program Files (x86)\Google\Picasa3\ffmpeg.exe` (legacy)
5. `%LOCALAPPDATA%\PicasaVideoMod\ffmpeg\ffmpeg.exe`
6. `ffmpeg.exe` on `PATH`

If `ffmpeg.exe` is not present, movie export falls back automatically to Picasa's legacy LAV + WMV exporter.

### Configuration (`PicasaVideoMod.ini`)
On first launch of Picasa 3, a default config file is created at:
```
%LOCALAPPDATA%\PicasaVideoMod\PicasaVideoMod.ini
```
*(A fallback config next to `Picasa3.exe` is also honored if the `%LOCALAPPDATA%` file doesn't exist.)*

All `[Export]` encoding options reload on every export without restarting Picasa (changing `VerboseLog` or `Engine` requires a restart):
- `[General] VerboseLog=0` (`1` to enable detailed DirectShow graph, event, and hook tracing)
- `Engine=ffmpeg` (`ffmpeg` | `wmv`)
- `FfmpegPath=` (optional explicit path to `ffmpeg.exe`)
- `Mode=h264` (`h264` | `hevc` | `copy`; `copy` falls back to `h264` if rotated or incompatible with MP4)
- `Crf=18` (quality for `h264`/`hevc`, 0–51)
- `Preset=medium` (`libx264`/`libx265` speed preset)
- `AudioBitrate=192k` (AAC bitrate, or `copy`)
- `SquarePixels=1` (scales non-square SAR such as 16:9 anamorphic DVD rips into square pixels)
- `MaxHeight=0` (`0` = keep original height)
- `KeepFileTimestamps=1` (preserves source creation/modified timestamps)
- `ExtraArgs=` (optional extra FFmpeg output arguments appended before `-f mp4`)

### `[Raw]` Options (LibRaw + Lens Corrections)
- `EnableLibRaw=1` (`1` = use `mods\raw\libraw.dll`, `0` = fall back to legacy `dcraw v9.19`; restart required)
- `UseCameraWB=1` (`1` = camera As-Shot white balance, `0` = auto WB)
- `AutoBright=0` (`0` = preserve dark exposures/night skies, `1` = dcraw auto brightness)
- `HighlightMode=2` (`0`=clip, `1`=unclip, `2`=blend, `3-9`=rebuild)
- `FbddNoiseReduction=1` (`0`=off, `1`=light pre-demosaic NR, `2`=full)
- `WaveletDenoise=0` (wavelet denoise threshold; `0`=off, try `100-400` for high-ISO grain)
- `DemosaicQuality=2` (`0`=linear, `2`=PPG [fast], `3`=AHD, `11`=DHT, `12`=AAHD)
- `HalfSize=0` (`1` = faster half-size decode, `0` = full resolution)
- `LensCorrection=1` (applies embedded DNG `OpcodeList3` automatically, or Lensfun XML profiles from `mods\raw\lensfun\*.xml` for `.ORF`/`.ARW`/etc.)
- `LensVignetting=1` (radial vignetting correction in linear light)
- `LensAutoScale=1` (auto-zoom slightly to remove black borders after distortion correction)

*(For folders with previously cached broken `.ORF` thumbnails, right-click the folder in Picasa and choose **Refresh Thumbnails**.)*
Get the **32-bit (`x86`)** release of **LAV Filters** from GitHub (`Nevcairiel/LAVFilters/releases`):
- For Option A, download `LAVFilters-<ver>-x86.zip`, extract it, and pass the folder containing `LAVSplitter.ax`, `LAVVideo.ax`, `LAVAudio.ax`, `LAVFilters.Dependencies.manifest`, and the FFmpeg `*.dll` files. If copying manually into `C:\Program Files (x86)\Google\Picasa3\lav\`, make sure to include `LAVFilters.Dependencies.manifest` (required by Windows SxS; omitting it causes `err=14001`).
- For Option B, run the LAV Filters installer and make sure the **x86** filters are enabled.

*(After installing, you may need to trigger a folder rescan in Picasa or re-enable video scanning in Tools -> Options -> File Types so previously skipped `.mp4`/`.mov` files get indexed.)*

## Logs
Runtime logs are written to:
```
%TEMP%\PicasaVideoMod_Picasa3_<pid>.log
%TEMP%\PicasaVideoMod_MovieThumb_<pid>.log
```

## Uninstall
```powershell
# Remove winmm.dll only (keeps mods\ folder)
.\install.ps1 -Uninstall

# Remove winmm.dll and mods\ (plus any legacy lav\ / ffmpeg\ folders)
.\install.ps1 -Uninstall -RemoveMods
```
Or simply delete `C:\Program Files (x86)\Google\Picasa3\winmm.dll` (and `mods\` if desired).
