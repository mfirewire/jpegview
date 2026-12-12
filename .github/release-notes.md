# JPEGView v1.3.46-20261212

This release builds on v1.3.46-20261128. It is a correctness and hardening round — no new image formats and no major new features. It adds a confirmation dialog before batch rename/copy, recognises extensionless files by content, skips hidden/system directories and junctions/symlinks during folder traversal, protects read-only files from deletion, completes the settings migration, and fixes a long list of INI, EXIF, file-association and malformed-file issues. The RW1–RW5 device tests passed on 2026-12-12.

## What's new / Changed behavior

- **Batch rename/copy confirmation**: before changing anything, a dialog shows the live counts (files to rename, files to copy, folders to be created) and the first 3 examples; pre-check conflicts still appear first. If an operation fails you are asked whether to continue: choosing No stops the batch and undoes the operations already completed in this run as far as possible (copied files are deleted, renames are moved back, and folders created by this run are removed when they are empty); undo can fail, for example if a file is locked, and a folder created for the operation that just failed is not removed. Choosing Yes continues with the remaining operations, but a later failure can still undo the earlier ones. The "... (N)" counts now show the remainder beyond the listed examples/conflicts, not the total.
- **Extensionless files recognised by content**: files with no extension, or a trailing dot, are recognised in folder listings by their header magic, so an extensionless JPEG can be paged to; extensionless text files and `.gitignore` are still not listed. The TIFF checks in the GDI+ fallback likewise use the format sniffed at load instead of the file extension.
- **Folder traversal**: hidden, system and reparse-point (junction/symlink) directories are skipped, so images inside them no longer appear; genuine volume mount points are still traversed. Visited directories are deduplicated, and folder names sort by the same logical rules and direction as file names. Hidden/system **files** are still listed (see Accepted behaviour).
- **Read-only delete protection**: deleting a read-only file no longer silently moves it to the Recycle Bin; it is reported and stays in the list. Plain Delete still uses the Recycle Bin; Shift+Delete still deletes permanently, with a confirmation prompt.
- **Lossless crop**: the selection now shrinks inward to the MCU grid instead of expanding outward, so the cropped file no longer includes pixels outside the selection. A selection smaller than one MCU block reports that it is too small, and no file is written.
- **Transparency default**: the shipped `JPEGView.ini` and its template now set `TransparencyColor=128 128 128`, so transparent parts of images blend over middle gray by default instead of black. Existing user INI files keep their own value.
- **Settings migration and EXE mode**: migrating settings from AppData to the EXE directory stamps `StoreToEXEPath=true` onto the migrated copy and renames the AppData originals to `JPEGView.ini.migrated` / `KeyMap.txt.migrated` (an existing `.migrated` file is overwritten). In EXE mode, updating user settings and creating the INI from its template now really operate on the EXE INI, and the shipped INI header comment matches the current layout. See "Settings migration" below.
- **File associations**: the Default Programs capabilities list all 77 supported extensions; the JPEG family shares the `JPEGView.Document` ProgId with `image/jpeg` as the default MIME type; the own-ProgId hash exemption, honest HKLM unregister errors, Open-with MRU reuse/eviction and the HKCR registration check are fixed. User-defined extra extensions are still registered by the program at runtime only.
- **INI robustness**: keys are case-insensitive; spaces around `=` parse correctly; present-but-empty keys fall through to the global INI, then the default; numbered lists tolerate gaps; illegal enum values fall back to the documented default; both `LastModDate` and `LastModTime` sort by modification time; the `/ini` switch is matched as a token and accepts a tab separator; doubles round-trip with `%.17g`; several fallbacks now match the shipped INI; colour/rect/size values are parsed strictly and clamped; and the supported-suffix list is no longer capped at 128 entries. `/iniMy.ini` is not an `/ini` switch: unquoted as a first argument it is ignored as a parameter and the default INI is used, while a quoted `"/iniMy.ini"` as a first argument is taken as the startup file path.
- **KeyMap**: files are read as UTF-8 (a BOM no longer eats the first binding); modifier-only shortcuts are rejected; a missing `symbols.km` or symbol-table overflow is reported once instead of failing silently.
- **Localisation**: ten existing user-visible strings and two OCR strings are now present in all 29 strings files; they display in English until translated.
- **Smaller behaviour fixes**: slideshow-list absolute paths are checked against the supported extensions and an over-limit list warns instead of silently dropping its tail; a failed copy of just the file name leaves the previous clipboard contents intact; and the save/reload/print/batch-copy shortcuts no longer execute while a movie is playing.

## Bugs fixed

- **Navigation and file list**: Ctrl+R no longer re-anchors the folder wrap-around point at the file the list was opened with; a dot in a directory name is no longer misread as the file's extension; slideshow absolute paths are extension-checked; read-ahead and delete-navigation peeking no longer changes any navigation state (verified by code review against the navigation truth table, and the device navigation cases passed on 2026-12-12); and a request that failed to load and was deleted while loading no longer lingers as a NULL orphan.
- **Batch rename**: a target in an ancestor directory is correctly copied instead of moved; `%e` is empty for a file with no extension; a target path that does not fit in MAX_PATH is reported by the pre-check with nothing changed; and the remaining unchecked FormatMessage call sites now check for NULL.
- **EXIF**: the GPS altitude sign is read from both the EXIF-standard BYTE form and the SHORT form of AltitudeRef; scalar tags with a count of 0 no longer return undefined inline bytes; date strings are validated before use; and the GDI+ date property is copied bounded by its reported length.
- **Settings**: the suffix list is unbounded; failed INI write-backs report the INI path, and a failed Open With add/change/delete rolls the in-memory list back to match the disk; a user INI that cannot be created from its template is reported separately.
- **Other**: movie-mode shortcut interception, clipboard filename-helper checks, and a JPEG comment-save allocation-failure leak.

## Hardening / other

- The TIFF/RAW gate now validates every IFD that carries image data, not only the largest IFD; thumbnail IFDs are excluded. Honest limit: JPEG-compressed thumbnail IFDs and camera models outside the tested corpus (DCS/3FR/KDC) are not covered by the zero-false-reject evidence.
- ICC profiles larger than 16 MB are rejected in the PSD and JXL readers; ICC transform failures in the AVIF, HEIF, JXL and PSD readers are logged, one line per frame.
- Sixteen pixel-buffer allocations in BasicProcessing are size-checked, converter integer multiplications are clamped (including before allocation, so the clamp path cannot leak), saturation LUTs are clamped to the panel range, and a throwaway directory watcher whose worker does not stop within 1 s is deliberately leaked instead of freed, with its exception-unwind residual recorded.
- New batch-copy path and MCU crop tests; the Linux suite is at 1683 checks. The suite does not compile this round's comment/wording/version-string changes, so it is a no-regression witness only.

## Accepted behaviour

- The file list does not auto-refresh when the current file is renamed or deleted externally; use Reload to refresh.
- No UI indication is shown when an image falls back to the WIC decoder, and WIC fallback still does no colour management.
- Uninstalling removes EXE-mode user settings (`JPEGView.ini`) and the parameter library together with the install directory; this is intentional.
- Hidden and system **files** are still listed in folder navigation; opening such a file directly is unaffected.
- Forward history is still cleared after a batch rename or a save; it is kept when a file is deleted or the directory changes.
- A directory path that does not fit in MAX_PATH is truncated for the directory watcher and only logged; the watcher stays non-recursive (current directory only).

## Settings migration (R-13, upgrading users please read)

- Old location: `%APPDATA%\JPEGView\JPEGView.ini` (if a custom INI name was given on the command line, the same file name is used in both locations; KeyMap likewise).
- New location: `JPEGView.ini` in the directory containing `JPEGView.exe`.
- Automatic migration: on the first run of the new version, if there is no INI in the EXE directory and an old INI exists in AppData, the program copies it to the EXE directory, stamps `StoreToEXEPath=true` onto the copy, and reads the migrated file for this run; the AppData originals are renamed to `JPEGView.ini.migrated` and `KeyMap.txt.migrated`, overwriting any existing `.migrated` file.
- If an INI already exists in the EXE directory, automatic migration does not overwrite it and does not merge automatically. Choose one manual fix:
  1. Close JPEGView and merge the missing keys from the AppData INI into the EXE-directory INI (existing EXE-directory settings win); or
  2. Delete the EXE-directory INI and run once more to trigger automatic migration.
- Symptom guide: if your settings look reset after upgrading, an INI already existed in the EXE directory and the old AppData settings were orphaned; the steps above recover them.
- EXE mode needs a writable EXE directory; otherwise set `StoreToEXEPath=false` to use AppData.

## Known issues (not fixed in this version)

- F-L25: PSD/PSB files larger than 2 GB are unverified; no sample was available. This is the only remaining open item from the full-release review.
- Saving a JPEG always re-encodes lossily (decode, then re-encode; there is no lossless pass-through, even with no edits). Chroma subsampling is configurable in the INI (444/422/420, default 420) and quality defaults to 85 (INI-adjustable).
- Linear (already-demosaiced) DNG files are not supported; `DC120_WITH_JPEG.KDC` shows only its thumbnail (frozen, no longer investigated); OCR mixed-line, quote and `A - B` residuals remain; 16-bit CMYK PSD files show only the embedded thumbnail (8-bit CMYK works).
- Colour management (embedded ICC profiles) applies to JPEG and PNG. Exceptions: images decoded through the WIC fallback get no colour management, and CMYK JPEGs always convert — the switch only chooses between the embedded CMYK profile and the shipped cmyk.icm (a naive formula is the last resort).
- If lcms2 cannot open an embedded profile, the pixels stay unconverted but the save filter still strips a non-sRGB profile, so the saved file can be mis-tagged the other way; and the sRGB check does not look at the profile's tone curve.
- Saving a JPEG through the GDI+ path may strip a non-sRGB profile that GDI+ silently did not convert (the same class of issue as the lcms2 case above); no triggering profile has been found, so this is unconfirmed.
- Shift+Delete permanently deletes the current file from disk (with a confirmation prompt); it does not use the Recycle Bin. Plain Delete moves the file to the Recycle Bin.
- `.ico` and `.cur` files cannot be paged through; APNG double-buffering is not implemented; palette JP2 and `.avis` are unverified for lack of samples; `huge_dims.dng` carries no safety promise.
- GPS SHORT count≥3 remains an edge residual for the altitude sign.
- A file whose first load fails usually stays unopenable for the rest of the session; the dead request can be evicted under cache pressure, after which a non-RAW/TIFF file may load again on revisit.
- A path given with forward slashes does not open the image at all: the window shows the no-image empty state and no file list is built.
- Renaming with name sorting leaves the entry at its old position.
- Gain-map photos with transparency: the gain map is applied after alpha blending, so a transparent or semi-transparent gain-map photo renders slightly differently than before; real gain-map photos are opaque, so this is accepted rather than fixed.
- The brotli patch level cannot be confirmed from the binary itself; the upstream changelog is the only evidence. The ZIP-prediction PSD fix was validated against independent decoders and generated files, not a Photoshop-written sample, and the 65535×65535 JXL out-of-memory guard is covered by unit tests only.
- The Mozilla HDR-base reference vectors are verified by a documented manual step, not by CI.
- The VS2017 project is not kept in sync (only the main project is maintained); a Config xcopy gap, an HDR headroom-aware gamma proposal and a catch-path residual remain.
- This release ships as zip files only, with no MSI; the Win32 build is CI-built and was not device-tested.

## Downloads

| Platform | File |
|---|---|
| Windows x64 | `JPEGView-x64-v1.3.46-20261212.zip` |
| Windows x86 | `JPEGView-win32-v1.3.46-20261212.zip` |

Extract and run `JPEGView.exe`; no installer required.
