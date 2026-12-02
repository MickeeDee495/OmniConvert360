# OmniConvert360

**OmniConvert360** is a native, standalone on-console Xbox 360 utility for converting, ripping, extracting, repacking, and repairing Xbox 360 and Original Xbox game packages directly on an RGH/JTAG/BadUpdate Xbox 360 console—no PC required.

---

## Xbox 360 Installation

1. Copy the packaged **`OmniConvert360`** folder (`Release-Assets/OmniConvert360/OmniConvert360/`, containing `default.xex` and `OmniConvert360.xex`) onto your Xbox 360:
   - `Hdd1:\Apps\OmniConvert360\default.xex` (or `Hdd1:\Homebrew\OmniConvert360\default.xex`)
2. Launch **`OmniConvert360`** from **Aurora**, **Freestyle Dash**, or **XeXMenu**.

---

## Key Features

### 1. Five On-Console Conversion & Repair Modes (`LB` / `RB`)
- **GOD (`00007000` / `00005000`):**
  - Automatic, non-interactive standalone conversion of Xbox 360 (`00007000`) and Original Xbox (`00005000`) titles into `LIVE` + `SVOD` Games on Demand containers under `<DestDrive>\Content\0000000000000000\<TitleID>\<ContentType>\`.
  - Extracts clean NXE Storage titles (`0x411` / `0x1691`, clearing all 9 display-name locale slots) and PNG icons (`0x171A` / `0x571A`) directly from `nxeart`, `default.xex` (`XEX2` / `XDBF`, including LZX-compressed and > 256 KB `XDBF` resources), and `default.xbe` (`$$XTIMAGE` / `$$XSIMAGE` `XPR0` in DXT1, DXT3/5, ARGB32, A4R4G4B4, A1R5G5B5, and R5G6B5 linear/swizzled formats).
  - Automatically installs embedded `Content\0000000000000000\` DLC/Title Updates, strips `$SystemUpdate`, and routes `XEX_MODULE_PATCH` (`0x00000008`) executables to Extracted Folders.
- **Extracted Folder (`GAMES` / `XGAMES`):**
  - Extracts `.iso`, split `.iso.001`, archives, optical discs, or installed GOD packages into clean game folders.
- **XISO (`.iso` / `.iso.001`):**
  - Rebuilds balanced XISO (`MICROSOFT*XBOX*MEDIA`) images with automatic 4,000 MB FATX splitting.
- **Multi-Part ZIP (`.zip.001`):**
  - Packs game folders, ISOs, or GOD titles into FATX-safe multi-volume ZIP64 archives.
- **Fix GOD Names & Icons (Interactive Header Patcher):**
  - Scans `<DestDrive>\Content\0000000000000000\` for `00005000` and `00007000` GOD packages (supporting both `Iso2God`/retail `41,616`-block and `OmniConvert360` `41,412`-block `Data000x` layouts).
  - Presents a live icon previewer (with software `miniz` PNG fallback for indexed/palettized PNGs) across game data, existing headers, and save data, allows canceling with `B`, and patches titles/icons + `0x32C` SHA-1 in place without touching `Data0000..Data00xx`.

### 2. Resumable Queue & Persistent Logs
- **Queue Persistence (`game:\queue_state.txt`):** Saves queue state immediately as items are queued and as each item completes.
- **Persistent Text Logs (`game:\omniconvert_log.txt`):** Mirrors conversion, icon scan, and diagnostic output to disk.

---

## Controls

| Button | Action |
| :--- | :--- |
| **D-Pad Up / Down** | Move selection up or down |
| **LT / RT** | Fast page scroll (10 items) |
| **A** | Open folder / Queue item / Confirm icon |
| **X** | Queue entire selected folder |
| **LB / RB** | Cycle mode (`GOD`, `Extracted Folder`, `XISO`, `Multi-Part ZIP`, `Fix GOD Names & Icons`) |
| **Y** | Toggle destination drive (`Hdd1:\` / `Usb0:\`) |
| **START** | Execute queued batch |
| **B** | Cancel / Back / Exit |

---

## Building on Windows

```powershell
cd OmniConvert360
python build.py
```

Outputs `Release\OmniConvert360.xex` using the Xbox 360 XDK toolchain.
