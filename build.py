import os, struct, subprocess

DEV_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(DEV_ROOT, "sdk-compiler")
XEDK = os.environ.get("XEDK", r"C:\Program Files (x86)\Microsoft Xbox 360 SDK")
if not os.path.exists(os.path.join(XEDK, "include", "xbox", "xtl.h")):
    XEDK = os.path.join(DEV_ROOT, "sdk-xdk", "XDK")

INC = os.path.join(XEDK, "include", "xbox")
LIB = os.path.join(XEDK, "lib", "xbox")
ATG = os.path.abspath("Common")

ENV = os.environ.copy()
ENV["PATH"] = BIN + ";" + ENV.get("PATH", "")

OUT = os.path.abspath("Release")
os.makedirs(os.path.join(OUT, "Media", "Fonts"), exist_ok=True)

def run_tool(exe, args):
    res = subprocess.run([os.path.join(BIN, exe)] + args, env=ENV)
    if res.returncode != 0:
        raise SystemExit(f"Failed: {exe}")

font_xpr = os.path.join(OUT, "Media", "Fonts", "font.xpr")
run_tool("Bundler.exe", [os.path.abspath("Media/Fonts/font.rdf"), "-o", font_xpr])

UNARR_INC = os.path.join(DEV_ROOT, "X-Store", "unarr")
UNARR_COMPAT = os.path.join(UNARR_INC, "xbox_compat")
cflags = ["/nologo", "/c", "/O2", "/MT", "/EHsc-", "/GR-", "/GS-", "/Gy", "/W3", "/D", "NDEBUG", "/D", "_XBOX", "/D", "XBOX", f"/I{INC}", f"/I{os.path.join(XEDK, 'TechPreview', 'Jul12Compiler', 'include', 'xbox')}", f"/I{ATG}", f"/I{UNARR_INC}", f"/I{UNARR_COMPAT}"]
srcs = [
    "main.cpp",
    "god_engine.cpp",
    "archive_io.cpp",
    r"lzma\7zAlloc.c",
    r"lzma\7zArcIn.c",
    r"lzma\7zBuf.c",
    r"lzma\7zBuf2.c",
    r"lzma\7zCrc.c",
    r"lzma\7zCrcOpt.c",
    r"lzma\7zDec.c",

    r"lzma\7zStream.c",
    r"lzma\Alloc.c",
    r"lzma\Bcj2.c",
    r"lzma\Bra.c",
    r"lzma\Bra86.c",
    r"lzma\BraIA64.c",
    r"lzma\CpuArch.c",
    r"lzma\Delta.c",
    r"lzma\Lzma2Dec.c",
    r"lzma\LzmaDec.c",
    os.path.join(ATG, "AtgConsole.cpp"),
    os.path.join(ATG, "AtgDevice.cpp"),
    os.path.join(ATG, "AtgFont.cpp"),
    os.path.join(ATG, "AtgResource.cpp"),
    os.path.join(ATG, "AtgUtil.cpp"),
]
objs = []
for s in srcs:
    obj = os.path.join(OUT, os.path.splitext(os.path.basename(s))[0] + ".obj")
    objs.append(obj)
    run_tool("cl.exe", cflags + [f"/Fo{obj}", os.path.abspath(s)])

pe_out = os.path.join(OUT, "ISO2GOD.exe")
xex_out = os.path.join(OUT, "OmniConvert360.xex")
cfg_out = os.path.join(OUT, "xexconfig.xml")
libs = ["xapilib.lib", "d3d9.lib", "d3dx9.lib", "xgraphics.lib", "xboxkrnl.lib", "xaudio2.lib", os.path.join(DEV_ROOT, "X-Store", "Release", "miniz.lib"), os.path.join(DEV_ROOT, "X-Store", "Release", "unarr.lib")]
run_tool("link.exe", ["/nologo", "/INCREMENTAL:NO", "/DEBUG:NONE", "/OPT:REF", "/OPT:ICF", "/ENTRY:mainCRTStartup", "/SUBSYSTEM:XBOX", f"/LIBPATH:{LIB}", f"/OUT:{pe_out}"] + objs + libs)

spa_section = ""
icon64_path = os.path.abspath("Media/icon_64.png")
if os.path.exists(icon64_path):
    with open(icon64_path, "rb") as f:
        png_bytes = f.read()
    title_u16 = "OmniConvert360".encode("utf-16-be")
    xstr_body = struct.pack(">HHH", 1, 0x8000, len(title_u16)) + title_u16
    xstr_bytes = b"XSTR" + struct.pack(">II", 0x00010000, len(xstr_body)) + xstr_body
    xdbf_hdr = b"XDBF" + struct.pack(">IIIII", 0x00010000, 2, 2, 1, 1)
    entries = (
        struct.pack(">HQII", 2, 0x8000, 0, len(png_bytes)) +
        struct.pack(">HQII", 3, 1, len(png_bytes), len(xstr_bytes))
    )
    free_tbl = struct.pack(">II", len(png_bytes) + len(xstr_bytes), 0)
    spa_out = os.path.join(OUT, "4F4D0001.spa")
    with open(spa_out, "wb") as f:
        f.write(xdbf_hdr + entries + free_tbl + png_bytes + xstr_bytes)
    spa_section = f'<section name="4F4D0001" file="{spa_out}" memory="RO"/>'

with open(cfg_out, "w", encoding="ascii") as f:
    f.write(f'<xex><titleid id="0x4F4D0001"/><section name="font" file="{font_xpr}" memory="RO"/>{spa_section}</xex>\n')

run_tool("imagexex.exe", ["/nologo", f"/CONFIG:{cfg_out}", f"/IN:{os.path.join(OUT, 'ISO2GOD.pe')}", f"/OUT:{xex_out}"])
print("SUCCESS! Built", xex_out)
