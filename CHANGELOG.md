# Changelog

## v3.1 - Direct Single-Pass Streaming ZIP -> GOD / Folder & Resilient 2-Stage Retry Queue

### Direct Single-Pass Streaming ZIP Engine (`god_engine.cpp` / `god_engine.h`)
- **Direct ZIP → GOD (`ConvertZipToGodDirect`):**
  - Streams `.iso` entries straight out of single `.zip` and multi-part `.zip.001`/`.zip.002`… archives directly into staged GOD `Data0000..Data00xx` files — **completely skipping the 7.3 GiB temp ISO extraction step**.
  - Detects XGD2 (`0x0FD90000`), XGD3 (`0x02080000`), OG Xbox (`0x18300000`), and raw XISO (`0x0`) partitions on the fly, reads metadata back via `GodDiscStream::OpenDataDir`, trims unused trailing padding parts/blocks to exact partial-trim size, chains Master Hash Tables, renames into `Content\0000000000000000\<TitleID>\<00007000|00005000>\`, and writes the `LIVE` header.
- **Direct ZIP → Folder (`ConvertZipToFolderDirect`):**
  - Streams `.iso` files straight out of `.zip` / `.zip.001` archives into `GAMES\` or `XGAMES\` (automatically skipping `$SystemUpdate` / `$$ystemUpdate`) with zero temp ISO.
- **Unconditional Standard Fallback:**
  - Any unsupported ZIP, non-ISO archive, out-of-order XISO layout, or streaming error automatically cleans up staging and falls back to the standard `ExtractArchiveToDir` → `ConvertUniversal` pipeline.

### Resilient Per-Item Temp Folders, 2-Stage Retry Queue & Space Guard (`queue_persist.h` / `main.cpp`)
- **Enumerated Per-Item Temp Folders:** Each queued item gets an ID (`n1`, `n2`, …) and its own isolated temp directory (`<Dest>\omni_tmp\<id>`), preventing skipped/failed items from having their partial work overwritten by subsequent items.
- **Persistent 2-Stage Retry Queue (`game:\omni_retry_queue.txt`):**
  - Failed batch items preserve their temp folder and automatically transfer to the retry queue, which runs after the primary batch finishes.
  - **Retry 1/2 (Resume Temp):** Retries once using existing verified temp data.
  - **Retry 2/2 (Fresh):** If Retry 1 fails, clears temp data and moves the item to the **back** of the retry queue for one final fresh attempt.
  - **Permanent Failure Logging:** Items that fail both retries are cleaned up and permanently logged to `game:\omni_failed_log.txt`.
- **Disk Space Guard (10 GiB Floor):** Automatically purges the oldest Stage 1 retry temp folder (promoting that item to Stage 2 fresh retry) if destination free space drops below 10 GiB.

## v3.0 - Master Toolbox: Library Shortcuts, Auto-Routed Outputs, Portable Saves, Batch GOD Patcher & Full Conversion Matrix

### All-In-One GOD Patcher & Batch Toolbox (`main.cpp` / `god_engine.cpp` / `god_engine.h`)
- **11-Tool Interactive GOD Patcher Submenu:**
  - Quick Auto-Fix All, Edit/Fix Title Only (Automatic normalized title or Custom On-Screen Keypad + Multi-Disc sibling sync), Change/Fix NXE Icon Only (with **Custom User Icon support** from `game:\icons\`, `Hdd1:\icons\`, `Usb0:\icons\`, or `Usb1:\icons\` named `<TitleID>.png`/`.dds`/`.xbx`), Clear Embedded Icon, Verify & Fix Disc Number (Auto/Manual), Sync TitleID/MediaID/Content Type, Repair Header SHA-1 & SVOD Info, Unlock GOD License Header (`LIVE` + `0xFF`), Read-Only Full Header Audit, **Full GOD Data Integrity Verifier** (verifies all `Data0000..Data00xx` Master/Sub Hash Tables), and **Safe Header Backup / Restore / Delete** (`game:\header_backups\` with `"OMNIBAK1"` prefix, FATX-safe `<= 42`-char filenames, and both `40 KiB`/`0xA000` and `44 KiB`/`0xB000` header support).
- **Batch GOD Patcher (`X` in Mode 4):** One-click Batch Backup All Headers, Batch Unlock All Licenses, Batch Repair All SHA-1/SVOD, and Batch Full Integrity Verification.
- **List Badges:** Shows `[Disc X/Y]` and `[BAK]` status indicators directly in the GOD Patcher title list.

### Human-Readable Libraries, Auto-Routed Outputs & Portable Saves (`main.cpp` / `god_engine.cpp` / `archive_io.cpp` / `queue_persist.h`)
- **4 Human-Readable `[Library]` Root Shortcuts:**
  - **Installed GOD Games (All Drives)**, **Scan Folder Games (`default.xex` / `default.xbe` with resolved titles)**, **DLC, XBLA & Title Updates** (`[OG Xbox]`/`[Xbox 360]` + game title), and **Save Games (All Profiles)** (`[OG Xbox]`/`[Xbox 360]` + game title, automatically defaulting to ZIP backup regardless of active mode).
- **Automatic Platform & Category Output Routing:**
  - Automatically routes outputs to `GAMES\<Title>\` (360), `XGAMES\<Title>\` (OG), `ISOS\360\`, `ISOS\OG\`, `ZIPS\360\`, `ZIPS\OG\`, `ZIPS\DLC\`, `SAVES\360\`, and `SAVES\OG\` (all base folders configurable in `game:\settings.ini`).
- **Portable Save Game ZIPs & Auto-Negotiate Restore:**
  - Save ZIPs preserve `Content/PROFILEID/<TitleID>/00000001/<savefile>` (stripping the source `E000...` profile ID to generic `PROFILEID`).
  - Restoring a Save ZIP automatically negotiates the console's signed-in (or local) `E000...` profile via `XUserGetSigninInfo`, re-binds Profile ID (`0x371`) and rehashes SHA-1 (`0x32C`) when transferring across profiles, and leaves same-profile `CON ` signatures untouched.
- **Folder → Folder Smart Cleanup & Organization:**
  - Organizes extracted game folders into `<DestDrive>\<GAMES or XGAMES>\<Clean Title Name>\`, strips `$SystemUpdate`, auto-installs embedded `Content\0000000000000000\` packages, and removes the redundant embedded copy (also runs automatically after Disc/ISO/GOD/Archive → Folder extraction).

### Conversion Matrix & Multipart Archive Engine (`archive_io.cpp` / `god_engine.cpp` / `queue_persist.h`)
- **Complete Back-and-Forth Conversion Pipeline:**
  - Wired **Mode 3 (Multi-Part ZIP)** (including `Cdrom0:` → ZIP and Archive → ZIP) and **Archive → GOD / Folder / XISO / Save / DLC** directly into `ExecuteConversionBatch`.
  - Fixed **`Cdrom0:` → GOD** and **`GOD` → GOD** support in `ConvertToGodStandalone`.
  - Fixed **`sizeof(outP)` path truncation bug** on non-split `.iso` output and enabled FATX-safe `3.75 GiB` (`.iso.001`/`.iso.002`) splitting on **all** destinations (`Hdd1:\`, `Usb0:\`, `Usb1:\`).
  - Added `.xiso`, `.iso.000`, `.iso.00`, standalone STFS (`CON `/`LIVE`/`PIRS`), and `40 KiB` (`0xA000`) retail/Iso2God header detection.
- **Multipart Archive Input & ZIP Output Fixes:**
  - **Spanned `.z01`/`.zip` & Data Descriptors (`flags & 0x0008`):** Added ZIP/ZIP64 Central Directory parser and 4-byte `PK\x07\x08` spanning signature support (works whether selecting `.z01` or `.zip`).
  - **Raw Binary-Split `.rar.001` & 4-Digit `.part0001.rar`:** Fixed raw-split RAR stream handling so `.002+` volumes are not corrupted, and generalized `.partN.rar` zero-padding.
  - **Multi-Part ZIP Bundling & FATX Sanitization:** Preserves `Content/...` trees for GOD/DLC/Saves, bundles `<MID>` + `<MID>.data\` and full `.iso.001..999` series, sanitizes FATX-safe ZIP filenames (`<= 34` char base), and hardens extraction with `fwrite()` / `malloc()` error checks and `..` path-traversal sanitization.

### Bug Fixes & Quality-of-Life (`main.cpp` / `queue_persist.h` / `god_engine.cpp`)
- Fixed stack buffer overflow in `LoadAppFolders()` (`fgets` length matching `char line[256]`).
- Added **per-item `itemMode`** to `QueueItem` and `queue_state.txt` so switching modes with items queued never corrupts pending jobs, prevented duplicate queuing, and preserved `queue_state.txt` on item failures.
- Added destination **free-space pre-flight reporting** (`GetDiskFreeSpaceExA`) and **`Usb1:\`** destination drive support.
- Fixed `LoadSaverSettings()` not being called on startup, `resolvedTitle` self-initialization UB, `if (!dispTitle[0])` fallback check, `mode == 4` (A4R4G4B4) XBE icon decoding, Tool 5 color bleed & silent inspect failures, Mode 4 `Browse:` header & `B` exit behavior, and removed unreachable/duplicate code.

---

## v2.1 - Reliable GOD Title/Icon Extraction, Multi-Format XPR0/PNG Support & Interactive Patcher Fixes

### Standalone GOD Conversion (`god_engine.cpp`)
- **Fixed `GodDiscStream` Cross-Part & Multi-Tool Layout Reading:**
  - Fixed `leadHashes` off-by-one-block offset (`2` blocks for all `Data000x` parts, not just `Data0000`).
  - Fixed double-subtracted Sub-Hash Table 0 in `GodDiscStream::Open` (`remBlocks = physBlocks - 1`), which previously truncated the last ~84 KB of multi-part OG Xbox GODs right where `default.xbe`'s `$$XTIMAGE` section resides.
  - Added automatic `partDataBlocks` detection (`41,616` for `Iso2God`/retail GODs vs `41,412` for `OmniConvert360` GODs) and XGD `baseOffset` probing (`0`, `0x2080000`, `0xFD90000`, `0x18300000`).
- **Fixed Xbox 360 `XEX2` & Large `XDBF` Icon/Title Extraction:**
  - Expanded XEX2 header read from `0x2000` (8 KB) to `0x10000` (64 KB) so titles with `peOff >= 0x3000` (e.g., *Oblivion*, *Darksiders*, *Fable III*) decrypt and extract cleanly.
  - Added `ScanSeekableFileForXdbfTitle()` to seek directly into large (> 256 KB) `XDBF` resources on disk (`Hdd1:\xex_scan.tmp` / `game:\xex_scan.tmp`), prioritizing the official Xbox 360 Title Icon (`ns == 2, id == 0x8000`) and big-endian UTF-16 `XSTR` title strings.
  - Clamped LZX decompression window sizes (`[0x4000, 0x200000]`) and reduced the decompression buffer to 128 KB to prevent OOM crashes.
- **Fixed Original Xbox `XBE` & `XPR0` Icon Extraction:**
  - Added `XbeVaToFileOff()` to resolve `$$XTIMAGE`/`$$XSIMAGE` section names across virtual-to-raw mappings.
  - Parsed the `XPR0` `D3DTexture` format register (`0x18`) with full support for `DXT1`, `DXT3/5`, `A8R8G8B8`, `A4R4G4B4`, `A1R5G5B5`, `X1R5G5B5`, and `R5G6B5` in both linear and Morton-swizzled layouts.
  - Fixed `FitPngTo16KB()` (`D3DPOOL_SYSTEMMEM` → `D3DPOOL_DEFAULT`) so decoded > 16 KB icons resize cleanly to `<= 16 KB` on Xbox 360.
  - Preserved official `nxeart` disc icons in `ExtractIconFromDiscAssets()` instead of overwriting them with unrelated `.png` files.
- **Fixed `LIVE` Header Title Offsets:**
  - Corrected `ConvertToGodStandalone` title offsets (`0x412`/`0x1692` → `0x411`/`0x1691`) and cleared all 9 display-name locale slots (`0x900` bytes at `0x411`) before writing.

### Interactive GOD Header Patcher & Queue (`main.cpp` / `god_engine.cpp`)
- **Software PNG Preview Fallback (`DecodePngSoftwareToTex`):** Uses `miniz.lib` to decode 1/2/4/8-bit indexed/palettized PNGs (e.g., *Oblivion*) that Xbox 360 D3DX9 rejects with `0x88760B59`.
- **Fixed Preview Cache & Cross-Title Contamination:** Replaced the 4-byte preview cache key with a full FNV-1a buffer hash and read previews directly from memory instead of stale `game:\tmp_icons\` files.
- **Byte-Safe Little-Endian DDS Parsing (`RdLE32`):** Fixed PowerPC endianness and unaligned read faults when scanning DDS headers.
- **Always Include Save Data Candidates & Cancel Flow:** `CollectGodIconCandidatesEx` now always scans save data alongside game-data and header icons, `B` in the icon picker cancels and backs out cleanly without queuing, and `WriteQueueStateFile` persists queued items immediately on add for reliable resume after interruption.
