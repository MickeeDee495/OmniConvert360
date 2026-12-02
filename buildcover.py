"""
buildcover.py - Compiles an official Xbox 360 SPA (XDBF) title/icon resource
using XDK spac.exe and embeds it into Release\\OmniConvert360.xex via imagexex.exe.
Does not modify build.py. Run after build.py (requires Release\\ISO2GOD.pe and font.xpr).
"""
import os
import shutil
import subprocess

DEV_ROOT = r"C:\Users\User\Documents\Project\xbox360-dev"
BIN = os.path.join(DEV_ROOT, "sdk-compiler")
OUT = os.path.abspath("Release")

TITLE_ID_HEX = "4F4D0001"
TITLE_NAME = "OmniConvert360"

ENV = os.environ.copy()
ENV["PATH"] = BIN + ";" + ENV.get("PATH", "")


def run_tool(exe, args):
    cmd = [os.path.join(BIN, exe)] + args
    res = subprocess.run(cmd, env=ENV)
    if res.returncode != 0:
        raise SystemExit(f"Failed ({res.returncode}): {exe}")


def main():
    pe_in = os.path.join(OUT, "ISO2GOD.pe")
    font_xpr = os.path.join(OUT, "Media", "Fonts", "font.xpr")
    icon_64 = os.path.abspath(os.path.join("Media", "icon_64.png"))
    icon_512 = os.path.abspath("icon.png")
    xex_out = os.path.join(OUT, "OmniConvert360.xex")

    if not os.path.exists(pe_in) or not os.path.exists(font_xpr):
        raise SystemExit("Run build.py first so Release\\ISO2GOD.pe and font.xpr exist.")
    if not os.path.exists(icon_64):
        raise SystemExit(f"Missing 64x64 PNG icon: {icon_64}")

    # 1. Generate XDK .xlast project and compile official SPA via spac.exe
    xlast_path = os.path.join(OUT, f"{TITLE_ID_HEX}.xlast")
    spa_out = os.path.join(OUT, f"{TITLE_ID_HEX}.spa")

    xlast_xml = f"""<?xml version="1.0" encoding="utf-8"?>
<XboxLiveSubmissionProject Version="2.0.50912.02" xmlns="http://www.xboxlive.com/xlast">
  <GameConfigProject titleId="0x{TITLE_ID_HEX}" titleName="{TITLE_NAME}" titleType="1" projectVersion="1.0.0.0" schemaVersion="1.0.0.0">
    <LocalizedStrings defaultLocale="en-US">
      <SupportedLocale locale="en-US" />
      <LocalizedString id="32768" friendlyName="X_STRINGID_TITLENAME">
        <Translation locale="en-US">{TITLE_NAME}</Translation>
      </LocalizedString>
    </LocalizedStrings>
    <Images>
      <Image id="32768" friendlyName="X_IMAGEID_TITLE">
        <Path>{icon_64}</Path>
      </Image>
    </Images>
  </GameConfigProject>
</XboxLiveSubmissionProject>
"""
    with open(xlast_path, "w", encoding="utf-8") as f:
        f.write(xlast_xml)

    print("=== Compiling official SPA via spac.exe ===")
    run_tool("spac.exe", ["-nologo", "-noh", "-forceoverwrite", "-o", spa_out, xlast_path])

    # 2. Repack OmniConvert360.xex with font + official SPA section
    cfg_out = os.path.join(OUT, "xexconfig_cover.xml")
    with open(cfg_out, "w", encoding="ascii") as f:
        f.write(
            f'<xex>'
            f'<titleid id="0x{TITLE_ID_HEX}"/>'
            f'<section name="font" file="{font_xpr}" memory="RO"/>'
            f'<section name="{TITLE_ID_HEX}" file="{spa_out}" memory="RO"/>'
            f'</xex>\n'
        )

    print("=== Embedding official SPA into OmniConvert360.xex ===")
    run_tool("imagexex.exe", ["/nologo", f"/CONFIG:{cfg_out}", f"/IN:{pe_in}", f"/OUT:{xex_out}"])

    # 3. Also export Aurora custom cover folder (512x512 cover.png + 64x64 icon.png)
    cover_dir = os.path.join(OUT, "Aurora_Cover")
    os.makedirs(cover_dir, exist_ok=True)
    if os.path.exists(icon_512):
        shutil.copy2(icon_512, os.path.join(cover_dir, "cover.png"))
    shutil.copy2(icon_64, os.path.join(cover_dir, "icon.png"))

    print("SUCCESS! Embedded official SPA into:", xex_out)
    print("Aurora custom cover assets exported to:", cover_dir)


if __name__ == "__main__":
    main()
