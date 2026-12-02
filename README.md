c<p align="center">
  <img src="icon.png" width="128" height="128" alt="OmniConvert360 Icon" />
</p>

# OmniConvert360 v3.0

**Author:** **MickeeDee495**

**OmniConvert360** is a native, standalone on-console Xbox 360 master toolbox for converting, ripping, extracting, backing up, organizing, auditing, and repairing Xbox 360 and Original Xbox games, DLC, XBLA, Title Updates, and Save Games directly on an RGH/JTAG/BadUpdate Xbox 360 console—no PC required.

---

## Xbox 360 Installation

1. Download **`OmniConvert360.xex`** from the [Releases](https://github.com/MickeeDee495/OmniConvert360/releases) page.
2. Copy it (renamed to `default.xex` if launching from a folder) onto your Xbox 360:
   - `Hdd1:\Apps\OmniConvert360\default.xex` (or `Hdd1:\Homebrew\OmniConvert360\default.xex`)
3. Launch **`OmniConvert360`** from **Aurora**, **Freestyle Dash**, or **XeXMenu**.

---

## Complete Feature Overview & Usage Instructions

### 1. Human-Readable `[Library]` Root Shortcuts (Modes 0–3)
At the top of the source browser (right above `Hdd1:\`, `Usb0:\`, `Usb1:\`, and `Cdrom0:\`), four instant library views let you browse and queue content by human-readable title—just like the GOD Patcher:

- **`[Library] Installed GOD Games (All Drives)`:** Scans `00007000` (Xbox 360) and `00005000` (Original Xbox) GOD packages across `Hdd1:\`, `Usb0:\`, and `Usb1:\` (both `44 KiB` / `0xB000` and `40 KiB` / `0xA000` headers), showing `[OG Xbox]` / `[Xbox 360]`, `[Disc X/Y]`, `[BAK]`, and drive tags.
- **`[Library] Scan Folder Games (XEX / XBE)`:** Recursively scans `Hdd1:\`, `Usb0:\`, and `Usb1:\` for folders containing `default.xex` or `default.xbe`, resolving real game titles directly from the executable.
- **`[Library] DLC, XBLA & Title Updates`:** Lists installed `00000002` (`[DLC]`), `000D0000` (`[XBLA]`), and `000B0000` (`[TU]`) packages across all drives, prefixed with `[OG Xbox]` / `[Xbox 360]` and game name.
- **`[Library] Save Games (All Profiles)`:** Lists all profile save games (`Content\E000*\*\00000001\`) across all drives, prefixed with `[OG Xbox]` / `[Xbox 360]` and game name. **Selecting any save automatically falls back to Multi-Part ZIP backup regardless of the active output mode.**

---

### 2. Five Conversion & Repair Modes (`LB` / `RB`)
Every supported format (**Optical Disc `Cdrom0:\`**, **`.iso` / `.xiso` / split `.iso.001`**, **Extracted Game Folders**, **Installed GOD Packages**, **Standalone DLC / XBLA / TU / Saves**, and **Single/Multipart Archives**) converts seamlessly back and forth.

#### Mode 0 — GOD (`00007000` / `00005000`)
- Automatic, non-interactive conversion of Xbox 360 (`00007000`) and Original Xbox (`00005000`) games from ISO, split ISO, extracted folder, optical disc (`Cdrom0:\`), archive, or existing GOD into `LIVE` + `SVOD` packages under `<Dest>\Content\0000000000000000\<TitleID>\<ContentType>\`.
- Automatically extracts clean NXE Storage titles (`0x411` / `0x1691`, clearing all 9 display-name locale slots) and PNG icons (`0x171A` / `0x571A`) from `nxeart`, `default.xex` (`XEX2` / `XDBF`, including LZX-compressed and > 256 KB resources), and `default.xbe` (`$$XTIMAGE` / `$$XSIMAGE` `XPR0` in DXT1, DXT3/5, ARGB32, A4R4G4B4, A1R5G5B5, and R5G6B5 linear/swizzled formats).
- Automatically installs embedded `Content\0000000000000000\` DLC/Title Updates, strips `$SystemUpdate`, and routes `XEX_MODULE_PATCH` (`0x00000008`) executables to Extracted Folders for compatibility.

#### Mode 1 — Extracted Folder (`GAMES` / `XGAMES`)
- Extracts ISOs, split ISOs, optical discs, GOD packages, and archives into clean game folders.
- **Folder → Folder Smart Cleanup & Organization:** Queueing an existing extracted folder organizes it into `<Dest>\<GAMES or XGAMES>\<Clean Title Name>\`, strips `$SystemUpdate`, auto-installs any embedded `Content\0000000000000000\` packages (DLC / Title Updates), and removes the redundant embedded copy.

#### Mode 2 — XISO (`.iso` / `.iso.001`)
- Rebuilds balanced XISO (`MICROSOFT*XBOX*MEDIA`) images from folders, GODs, optical discs, or archives into **`<Dest>\ISOS\360\`** or **`<Dest>\ISOS\OG\`**.
- Automatically splits images larger than `3.75 GiB` (`0xF0000000`) into FATX-safe `.iso.001` / `.iso.002` parts on **all** destinations (`Hdd1:\`, `Usb0:\`, `Usb1:\`).

#### Mode 3 — Multi-Part ZIP (`.zip.001`) & Portable Save Backups
- **Input Archive Extraction (All Modes):** Extracts single and multipart **ZIP** (`.zip`, `.zip.001`, spanned `.z01`/`.zip` with ZIP64 & Data Descriptors), **7-Zip** (`.7z`, `.7z.001`), and **RAR** (`.rar`, `.rar.001`, `.part1.rar` / `.part0001.rar`, `.r00`..`.r99`).
- **Output Generation:** Always generates standard FATX-safe multi-volume ZIP64 archives (`.zip.001`) for maximum compatibility, automatically preserving:
  - Full `Content/0000000000000000/<TitleID>/<Type>/...` trees for GOD (`<MID>` + `<MID>.data\`) and DLC/XBLA/TU.
  - Full `.iso.001..999` split ISO series.
  - **Portable Save Game ZIPs:** Strips the source `E000...` profile ID to generic **`Content/PROFILEID/<TitleID>/00000001/<savefile>`** inside the ZIP.
- **Restoring Save / DLC / GOD ZIPs:** Browse to any backed-up `.zip.001` in Modes 0–2 and queue it to restore:
  - **Save Games** automatically negotiate the console's currently signed-in local offline profile (via `XUserGetSigninInfo`), or fall back to the first `E000*` profile on the drive. If restoring to a **different profile**, OmniConvert360 automatically re-binds the 8-byte Profile ID (`0x371`) and rehashes the STFS header SHA-1 (`0x32C`); if restoring to the **same profile**, the original `CON ` signature is preserved untouched.

---

### 3. Automatic Output Folder Routing
Every conversion is automatically classified by platform and content type and routed to clean folders on the selected destination drive (`Y`):

| Output Type | Xbox 360 | Original Xbox | DLC / XBLA / TU |
| :--- | :--- | :--- | :--- |
| **GOD** | `Content\0000000000000000\<TID>\00007000\` | `Content\0000000000000000\<TID>\00005000\` | `Content\0000000000000000\<TID>\<00000002\|000D0000\|000B0000>\` |
| **Extracted Folder** | `GAMES\<CleanTitle>\` | `XGAMES\<CleanTitle>\` | Auto-installed to `Content\0000000000000000\` |
| **XISO** | `ISOS\360\<CleanTitle>.iso` | `ISOS\OG\<CleanTitle>.iso` | — |
| **Multi-Part ZIP** | `ZIPS\360\` | `ZIPS\OG\` | `ZIPS\DLC\` |
| **Save Games (Auto → ZIP)** | `SAVES\360\` | `SAVES\OG\` | — |

Customize the base folder names anytime in **`game:\settings.ini`**:
```ini
GAMES_DIR=GAMES
XGAMES_DIR=XGAMES
ISOS_DIR=ISOS
ZIPS_DIR=ZIPS
SAVES_DIR=SAVES
```

---

### 4. All-In-One GOD Patcher (Mode 4 — 11 Single-Title Tools + 4 Batch Tools)
Scans `<DestDrive>\Content\0000000000000000\` for `00005000` and `00007000` GOD packages (supporting both `Iso2God`/retail `41,616`-block and `OmniConvert360` `41,412`-block `Data000x` layouts, plus `40 KiB` and `44 KiB` headers).

#### Single-Title Tools (Press `A` on any GOD title)
1. **Quick Auto-Fix All** — Queues automatic Title + Icon + Disc # + SHA-1 repair.
2. **Edit / Fix Title Name Only** — Automatic normalized title or **Custom On-Screen Keypad**, with optional **Multi-Disc Sibling Sync** across all discs sharing the same TitleID.
3. **Change / Fix NXE Icon Only** — Live D3DX + `miniz` software PNG previewer (supports 1/2/4/8-bit indexed/palettized PNGs) across custom user icons, game data, save data, and current header slots.
4. **Clear Embedded Icon From Header** — Removes `0x171A` / `0x571A` icon data and rehashes `0x32C`.
5. **Verify & Fix Disc Number** — Auto-detects `0x366`/`0x367` from executable or allows manual 1–9 override.
6. **Verify & Fix TitleID / MediaID / Content Type** — Syncs `0x344`/`0x354`/`0x360` from the game executable.
7. **Verify & Repair Header SHA-1 & SVOD Info** — Recalculates `Data0000` MHT `topHash` (`0x37D`), part count (`0x39D`), total size (`0x3A1`), and header SHA-1 (`0x32C`).
8. **Unlock GOD License Header** — Applies `LIVE` magic + `0xFF` RGH/JTAG license mask and rehashes `0x32C`.
9. **Inspect Full Header & Disc Info** — Read-only diagnostic audit (TitleID, MediaID, Magic, License status, SHA-1, TopHash, Disc #, Part count, Icon sizes, Backup status).
10. **Verify Full GOD Data Integrity** — Full deep check of Header SHA-1, `Data0000` root hash, and every `Data0000..Data00xx` Master & Sub Hash Table.
11. **Backup / Restore / Delete Header** — Safely stores `OMNIBAK1`-prefixed backups in `game:\header_backups\` (using FATX-safe `<= 42`-char filenames) so Aurora/FSD/NXE never scan backups as duplicate games.

#### Batch GOD Tools (Press `X` in Mode 4)
- **Batch Backup ALL Headers** (`game:\header_backups\`)
- **Batch Unlock ALL License Headers** (`LIVE` + `0xFF`)
- **Batch Repair ALL SHA-1 / SVOD Info**
- **Batch Verify Full GOD Data Integrity** (runs deep hash-table verification across every installed GOD on the selected drive)

---

### 5. Custom NXE Icon Support (How To Use)
You can supply your own custom NXE Storage icons for any Xbox 360 or Original Xbox GOD title:

1. Create an **`icons`** folder in any of these locations:
   - `game:\icons\` (inside your OmniConvert360 folder — recommended)
   - `Hdd1:\icons\`
   - `Usb0:\icons\` or `Usb1:\icons\`
2. Name your image file starting with the game's **8-character hex TitleID** (uppercase or lowercase):
   - Single icon: `4D5308D6.png`
   - Multiple choices for the same title: `4D5308D6_1.png`, `4D5308D6_alt.png`
3. **Supported Image Formats & Sizes:**
   - **Recommended (lossless direct embed):** **`64×64` PNG**, **`<= 16 KB`** (`16,384` bytes max for NXE Storage slots `0x171A` / `0x571A`). Standard 24-bit/32-bit RGBA and 1/2/4/8-bit indexed/palettized PNGs are all supported.
   - **Auto-converted formats:** Larger **`.png`**, **`.dds`**, or Original Xbox **`.xbx`** (`XPR0` DXT1/DXT3/DXT5/ARGB/RGB565) files up to **`512 KB`** are automatically decoded and resized/fitted down to `<= 16 KB` PNG on-console.
4. Open **Mode 4 (All-In-One GOD Patcher)** → select your game → **Tool 3: Change / Fix NXE Icon Only**.
5. Your custom icon(s) appear right at the top of the candidate list (`Custom Icon [4D5308D6.png]`) with a live visual preview — press **`A`** to apply it to both `0x171A` & `0x571A` and automatically rehash `0x32C`.

*\* Properly formatted images of any filename can also be placed directly in the title's save path (`Hdd1:\Content\E000...\<TitleID>\00000001\` for Xbox 360 or `Hdd1:\Compatibility\Xbox1\UDATA\<TitleID>\` for Original Xbox) for automatic detection.*

---

### 6. Resumable Queue, Aurora Launch, Screensavers & Timestamped Logs
- **Per-Item Mode Queue Persistence (`game:\queue_state.txt`):** Saves each queued item's path and mode immediately as items are added and completed, with destination free-space pre-flight reporting and automatic resume prompt if interrupted.
- **Aurora One-Shot Launch (`game:\target.txt` + Included Utility Script):**
  - Copy `AuroraScript\OmniConvert360\Main.lua` into **`Aurora\User\Scripts\Utility\OmniConvert360\Main.lua`** to pick games from Aurora's human-readable library, browse any drive/folder/ISO/archive, or rip `Cdrom0:\`, choose **Output Format** (`GOD`, `Extracted Folder`, `XISO`, or `Multi-Part ZIP`), destination drive, and delete-after option directly from Aurora.
  - Manual `game:\target.txt` format (4 lines):
    1. `<SourcePath>`
    2. `<DestDrive>` (e.g. `Hdd1:\`, `Usb0:\`, `Usb1:\`)
    3. `<DeleteAfter: 0 or 1>`
    4. `<OutMode: 0=GOD, 1=Folder, 2=XISO, 3=Multi-Part ZIP>` *(optional, defaults to `0`)*
- **Full-Screen Idle & Completion Screensavers (`BACK`):** Edge-to-edge 720p **Confetti**, **Matrix Digital Rain**, and **Starfield Warp** with **10 color themes** (`Rainbow (8-Color)`, `Matrix Green`, `Cyber Cyan`, `Solar Gold`, `Crimson Red`, `Pure White`, `Blaze Orange`, `Electric Blue`, `Royal Purple`, and `Neon Pink`) saved to `game:\screensaver.ini`. Idle mode activates after 60s with no static text box for burn-in reduction.
- **Timestamped Diagnostic Logs (`game:\omniconvert_log.txt`):** Every operation and error is logged with `[YYYY-MM-DD HH:MM:SS]` timestamps, exact file paths, byte counts, and system error codes.
- **Missing Save Data Report (`game:\needs_savedata.txt`):** Lists titles where save-data icon fallback may help.

---

## Controls

| Button | Action |
| :--- | :--- |
| **D-Pad Up / Down** | Move selection up or down |
| **LT / RT** | Fast page scroll (10 items) |
| **A** | Open library/folder / Queue item / Open GOD Patcher submenu |
| **X** | Queue entire selected folder (Modes 0–3) / Open **Batch GOD Tools** (Mode 4) |
| **LB / RB** | Cycle mode (`GOD`, `Extracted Folder`, `XISO`, `Multi-Part ZIP`, `All-In-One GOD Patcher`) |
| **Y** | Cycle destination drive (`Hdd1:\` / `Usb0:\` / `Usb1:\`) |
| **START** | Execute queued batch |
| **BACK** | Open Screensaver Settings |
| **B** | Cancel / Back / Exit |

---

## Building on Windows

Requires the Xbox 360 XDK toolchain and `miniz.lib` (configure `DEV_ROOT` in `build.py`):

```powershell
cd OmniConvert360
python build.py
```

Outputs `Release\OmniConvert360.xex`.
