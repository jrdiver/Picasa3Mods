PicasaMod - Modern Video, MP4 Export, RAW & Fixes for Google Picasa 3.9.141.259
================================================================================

REQUIREMENTS
- Windows 10 / 11 (64-bit recommended; 32-bit Windows supported if optional
  32-bit mods\raw\libraw.dll is present)
- Google Picasa 3.9.141.259 already installed

WHAT IT ADDS (WITHOUT MODIFYING PICASA3.EXE ON DISK)
- Modern video playback & thumbnails (.mp4, .mov, .m4v, .3gp, .3g2, .m2v,
  .webm, .mts, .m2ts, .flv, .ogv, .ogg, H.264 & H.265/HEVC) via LAV Filters
- Modern MP4 movie export (H.264 / HEVC / stream copy) via FFmpeg with live
  progress/cancel, trim & rotation, timestamp preservation, and square pixels
- Modern RAW decoding via a persistent 64-bit out-of-process LibRaw helper in
  both Picasa 3 and Picasa Photo Viewer (fixes newer .ORF/.ARW/.DNG, adds
  .ORI/.CR3/.RWL/.IIQ/.GPR/.FFF, camera tone matching, clean white highlights)
- Automatic lens corrections: DNG OpcodeList3, Sony .ARW embedded SubIFD tables
  (distortion, lateral CA, vignetting), and Lensfun XML profiles
- Allows HDDs/shares/subst drives mapped to A: and B: to appear in Folder
  Manager and Add Folder to Picasa
- Writes watchedfolders.txt atomically (temp + flush + replace) so crashes
  cannot truncate watched folders back to Scan Once
- Built-in Settings dialog: Tools -> PicasaMod Options... (or Ctrl+Shift+M)

QUICK INSTALL
1. Extract the ENTIRE ZIP file to a temporary folder (do not run from inside
   the ZIP preview window).
2. Close Google Picasa 3 and Picasa Photo Viewer.
3. Double-click install.bat (accept the Administrator UAC prompt).
4. Launch Picasa 3!
   - For previously skipped video folders, re-enable video types in
     Tools -> Options -> File Types or rescan.
   - For existing RAW folders, right-click the folder -> Refresh Thumbnails.

MANUAL INSTALL
Copy everything inside payload\ (winmm.dll, version.dll, and the mods\ folder)
directly into your Picasa 3 folder (usually C:\Program Files (x86)\Google\Picasa3\).

SETTINGS & LOGS
- Options UI : Tools -> PicasaMod Options... (or Ctrl+Shift+M)
- Config INI : %LOCALAPPDATA%\PicasaMod\PicasaMod.ini (auto-created on launch)
- Logs       : %TEMP%\PicasaMod_*.log

WINDOWS DEFENDER / ANTIVIRUS NOTE
Unsigned 32-bit proxy DLLs named winmm.dll occasionally trigger a heuristic
false positive (e.g. Wacatac!ml) in Windows Defender. If blocked, verify the
file hashes against SHA256SUMS.txt on the release page and add an exclusion for:
  C:\Program Files (x86)\Google\Picasa3\winmm.dll

UNINSTALL
Double-click uninstall.bat (or manually delete winmm.dll, version.dll, and
mods\ from your Picasa 3 folder). Stock Picasa 3 is restored completely.

LICENSES
PicasaMod is licensed under GNU GPL v3.0 (see LICENSE).
Third-party components and licenses are listed in THIRD_PARTY_NOTICES.txt and
the licenses\ folder.
