#include <xtl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <vector>
#include <string>
#include <algorithm>
#include "AtgConsole.h"
#include "AtgInput.h"
#include "AtgUtil.h"
#include "god_engine.h"
#include "archive_io.h"

#ifndef INVALID_FILE_ATTRIBUTES
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#endif

typedef struct _XBOX_STRING {
    USHORT Length;
    USHORT MaximumLength;
    PCHAR Buffer;
} XBOX_STRING, *PXBOX_STRING;

extern "C" LONG WINAPI ObCreateSymbolicLink(PXBOX_STRING SymbolicLinkName, PXBOX_STRING DeviceName);

namespace ATG { D3DDevice* g_pd3dDevice = NULL; }
static ATG::Console g_con;
extern std::vector<std::string> g_needSaveTitles;
IDirect3DDevice9 *g_pSharedD3DDevice = NULL;
static bool g_clearNext = false;

void LogPrintf(const char *fmt, ...) {
    char buf[2048];
    va_list args;
    va_start(args, fmt);
    _vsnprintf(buf, sizeof(buf) - 1, fmt, args);
    buf[sizeof(buf) - 1] = '\0';
    va_end(args);
    FILE *lf = fopen("game:\\omniconvert_log.txt", "a"); if (lf) { fputs(buf, lf); fclose(lf); }
    if (g_clearNext) { g_con.Clear(); g_clearNext = false; }
    g_con.Format("%s", buf); g_con.Render();
}

static void ClearScreen() { g_clearNext = true; }

static void MountDrives() {
    struct { const char *link; const char *dev; } mounts[] = {
        { "\\??\\Hdd1:", "\\Device\\Harddisk0\\Partition1" },
        { "\\??\\Usb0:", "\\Device\\Mass0" },
        { "\\??\\Usb1:", "\\Device\\Mass1" },
    };
    for (int i = 0; i < 3; ++i) {
        XBOX_STRING sLink = { (USHORT)strlen(mounts[i].link), (USHORT)strlen(mounts[i].link) + 1, (PCHAR)mounts[i].link };
        XBOX_STRING sDev  = { (USHORT)strlen(mounts[i].dev),  (USHORT)strlen(mounts[i].dev) + 1,  (PCHAR)mounts[i].dev };
        ObCreateSymbolicLink(&sLink, &sDev);
    }
}




struct IconPreviewVtx {
    float x, y, z;
    float u, v;
};

static IDirect3DVertexDeclaration9 *g_pIconVtxDecl = NULL;
static IDirect3DVertexShader9 *g_pIconVS = NULL;
static IDirect3DPixelShader9 *g_pIconPS = NULL;
static bool g_bIconShadersInit = false;

static IDirect3DDevice9 *GetPreviewDevice() {
    if (ATG::g_pd3dDevice) return (IDirect3DDevice9 *)ATG::g_pd3dDevice;
    return g_pSharedD3DDevice;
}

static bool EnsureIconPreviewShaders(IDirect3DDevice9 *dev) {
    if (!dev) return false;
    if (g_bIconShadersInit) return (g_pIconVtxDecl && g_pIconVS && g_pIconPS);
    g_bIconShadersInit = true;

    const D3DVERTEXELEMENT9 elems[] = {
        { 0,  0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 0, 12, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
        D3DDECL_END()
    };
    if (FAILED(dev->CreateVertexDeclaration(elems, &g_pIconVtxDecl))) return false;

    const char *vsSrc =
        "vs_2_0\n"
        "dcl_position v0\n"
        "dcl_texcoord0 v1\n"
        "def c0, 0.0015625, -0.00277778, 0.0, 1.0\n"
        "def c1, -1.0, 1.0, 0.0, 0.0\n"
        "mad oPos.xy, v0.xy, c0.xy, c1.xy\n"
        "mov oPos.zw, c0.zw\n"
        "mov oT0, v1\n";

    const char *psSrc =
        "ps_2_0\n"
        "dcl_2d s0\n"
        "dcl t0\n"
        "texld r0, t0, s0\n"
        "mov oC0, r0\n";

    LPD3DXBUFFER vsCode = NULL, vsErr = NULL;
    LPD3DXBUFFER psCode = NULL, psErr = NULL;
    if (SUCCEEDED(D3DXAssembleShader(vsSrc, (UINT)strlen(vsSrc), NULL, NULL, 0, &vsCode, &vsErr)) && vsCode) {
        dev->CreateVertexShader((const DWORD *)vsCode->GetBufferPointer(), &g_pIconVS);
    }
    if (SUCCEEDED(D3DXAssembleShader(psSrc, (UINT)strlen(psSrc), NULL, NULL, 0, &psCode, &psErr)) && psCode) {
        dev->CreatePixelShader((const DWORD *)psCode->GetBufferPointer(), &g_pIconPS);
    }
    if (vsCode) vsCode->Release();
    if (vsErr)  vsErr->Release();
    if (psCode) psCode->Release();
    if (psErr)  psErr->Release();

    return (g_pIconVtxDecl && g_pIconVS && g_pIconPS);
}

static std::string BuildIconTextFallback(const unsigned char *pngBytes, unsigned int pngLen) {
    if (!pngBytes || pngLen < 16) {
        return "  [Text Preview: No icon bytes available]\n";
    }
    const char *shades = " .:-=+*#%@";
    const int rows = 6, cols = 16;
    std::string out = "  [Text Fallback Preview]\n";
    unsigned int payloadStart = 8;
    unsigned int span = (pngLen > payloadStart) ? (pngLen - payloadStart) : 1;
    for (int r = 0; r < rows; ++r) {
        out += "  ";
        for (int c = 0; c < cols; ++c) {
            unsigned int idx = payloadStart + (unsigned int)((((r * cols + c) + 1) * (unsigned long long)span) / (rows * cols));
            if (idx >= pngLen) idx = pngLen - 1;
            unsigned char b = pngBytes[idx];
            int sIdx = (b * 9) / 255;
            if (sIdx < 0) sIdx = 0;
            if (sIdx > 9) sIdx = 9;
            out.push_back(shades[sIdx]);
        }
        out += "\n";
    }
    return out;
}

extern "C" int mz_uncompress(unsigned char *pDest, unsigned long *pDest_len, const unsigned char *pSource, unsigned long source_len);

static unsigned int PngRdBE32(const unsigned char *p) {
    return ((unsigned int)p[0] << 24) | ((unsigned int)p[1] << 16) | ((unsigned int)p[2] << 8) | (unsigned int)p[3];
}

static unsigned char PngPaeth(int a, int b, int c) {
    int p = a + b - c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) return (unsigned char)a;
    if (pb <= pc) return (unsigned char)b;
    return (unsigned char)c;
}

static bool DecodePngSoftwareToTex(IDirect3DDevice9 *dev, const unsigned char *png, unsigned int len, IDirect3DTexture9 **outTex) {
    if (!dev || !png || !outTex || len < 33) return false;
    if (png[0] != 0x89 || png[1] != 0x50 || png[2] != 0x4E || png[3] != 0x47) return false;
    unsigned int w = 0, h = 0;
    unsigned char bitDepth = 0, colorType = 0, interlace = 0;
    unsigned char plte[256 * 3]; memset(plte, 0, sizeof(plte));
    unsigned char trns[256]; memset(trns, 255, sizeof(trns));
    unsigned int plteCnt = 0;
    std::vector<unsigned char> idat;
    unsigned int pos = 8;
    while (pos + 12 <= len) {
        unsigned int cLen = PngRdBE32(png + pos);
        const unsigned char *cType = png + pos + 4;
        if (pos + 12ULL + cLen > len) break;
        const unsigned char *cData = png + pos + 8;
        if (memcmp(cType, "IHDR", 4) == 0 && cLen >= 13) {
            w = PngRdBE32(cData); h = PngRdBE32(cData + 4);
            bitDepth = cData[8]; colorType = cData[9]; interlace = cData[12];
        } else if (memcmp(cType, "PLTE", 4) == 0) {
            plteCnt = cLen / 3; if (plteCnt > 256) plteCnt = 256;
            memcpy(plte, cData, plteCnt * 3);
        } else if (memcmp(cType, "tRNS", 4) == 0 && colorType == 3) {
            unsigned int tc = cLen < 256 ? cLen : 256;
            memcpy(trns, cData, tc);
        } else if (memcmp(cType, "IDAT", 4) == 0 && cLen > 0) {
            idat.insert(idat.end(), cData, cData + cLen);
        } else if (memcmp(cType, "IEND", 4) == 0) {
            break;
        }
        pos += 12 + cLen;
    }
    if (w == 0 || h == 0 || w > 512 || h > 512 || interlace != 0 || idat.empty()) return false;
    unsigned int channels = (colorType == 6) ? 4 : (colorType == 2) ? 3 : (colorType == 4) ? 2 : 1;
    if (bitDepth != 8 && !(colorType == 3 && (bitDepth == 4 || bitDepth == 2 || bitDepth == 1))) return false;
    unsigned int rowBytes = (w * channels * bitDepth + 7) / 8;
    unsigned int bpp = (channels * bitDepth + 7) / 8;
    unsigned long rawCap = (unsigned long)(h * (rowBytes + 1));
    std::vector<unsigned char> raw(rawCap, 0);
    unsigned long rawLen = rawCap;
    if (mz_uncompress(&raw[0], &rawLen, &idat[0], (unsigned long)idat.size()) != 0 || rawLen < rawCap) return false;

    std::vector<unsigned char> prev(rowBytes, 0), cur(rowBytes, 0);
    IDirect3DTexture9 *pTex = NULL;
    if (FAILED(dev->CreateTexture(w, h, 1, 0, D3DFMT_LIN_A8R8G8B8, D3DPOOL_DEFAULT, &pTex, NULL)) || !pTex) return false;
    D3DLOCKED_RECT lr;
    if (FAILED(pTex->LockRect(0, &lr, NULL, 0))) { pTex->Release(); return false; }

    for (unsigned int y = 0; y < h; ++y) {
        const unsigned char *srcRow = &raw[y * (rowBytes + 1)];
        unsigned char flt = srcRow[0];
        for (unsigned int i = 0; i < rowBytes; ++i) {
            unsigned char x = srcRow[1 + i];
            unsigned char a = (i >= bpp) ? cur[i - bpp] : 0;
            unsigned char b = prev[i];
            unsigned char c = (i >= bpp) ? prev[i - bpp] : 0;
            if (flt == 1) x = (unsigned char)(x + a);
            else if (flt == 2) x = (unsigned char)(x + b);
            else if (flt == 3) x = (unsigned char)(x + ((a + b) >> 1));
            else if (flt == 4) x = (unsigned char)(x + PngPaeth(a, b, c));
            cur[i] = x;
        }
        unsigned int *dst = (unsigned int *)((unsigned char *)lr.pBits + y * lr.Pitch);
        for (unsigned int x = 0; x < w; ++x) {
            unsigned int r = 0, g = 0, b = 0, a = 255;
            if (colorType == 6) { r = cur[x*4]; g = cur[x*4+1]; b = cur[x*4+2]; a = cur[x*4+3]; }
            else if (colorType == 2) { r = cur[x*3]; g = cur[x*3+1]; b = cur[x*3+2]; }
            else if (colorType == 0) { r = g = b = cur[x]; }
            else if (colorType == 4) { r = g = b = cur[x*2]; a = cur[x*2+1]; }
            else if (colorType == 3) {
                unsigned int idx = 0;
                if (bitDepth == 8) idx = cur[x];
                else if (bitDepth == 4) idx = (cur[x >> 1] >> ((1 - (x & 1)) * 4)) & 0xF;
                else if (bitDepth == 2) idx = (cur[x >> 2] >> ((3 - (x & 3)) * 2)) & 0x3;
                else if (bitDepth == 1) idx = (cur[x >> 3] >> (7 - (x & 7))) & 0x1;
                if (idx < plteCnt) { r = plte[idx*3]; g = plte[idx*3+1]; b = plte[idx*3+2]; a = trns[idx]; }
            }
            dst[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
        prev.swap(cur);
    }
    pTex->UnlockRect(0);
    *outTex = pTex;
    return true;
}

static bool DrawCombinedIconPreview(const unsigned char *pngBytes, unsigned int pngLen) {
    static IDirect3DTexture9 *s_cachedTex = NULL;
    static unsigned int s_cachedLen = 0;
    static unsigned int s_cachedHash = 0;

    IDirect3DDevice9 *dev = GetPreviewDevice();
    if (!dev || !pngBytes || pngLen < 16) return false;
    if (!EnsureIconPreviewShaders(dev)) return false;

    unsigned int h = 2166136261U;
    for (unsigned int i = 0; i < pngLen; ++i) {
        h ^= (unsigned int)pngBytes[i];
        h *= 16777619U;
    }

    if (!s_cachedTex || s_cachedLen != pngLen || s_cachedHash != h) {
        if (s_cachedTex) { s_cachedTex->Release(); s_cachedTex = NULL; }
        IDirect3DTexture9 *pTex = NULL;
        HRESULT hr1 = D3DXCreateTextureFromFileInMemoryEx(
            dev, pngBytes, pngLen,
            D3DX_DEFAULT_NONPOW2, D3DX_DEFAULT_NONPOW2, 1,
            0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
            D3DX_DEFAULT, D3DX_DEFAULT, 0, NULL, NULL, &pTex
        );
        if (FAILED(hr1) || !pTex) {
            hr1 = D3DXCreateTextureFromFileInMemoryEx(
                dev, pngBytes, pngLen,
                64, 64, 1,
                0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
                D3DX_FILTER_LINEAR, D3DX_FILTER_LINEAR, 0, NULL, NULL, &pTex
            );
        }
        if (FAILED(hr1) || !pTex) {
            hr1 = D3DXCreateTextureFromFileInMemory(dev, pngBytes, pngLen, &pTex);
        }
        if (FAILED(hr1) || !pTex) {
            DecodePngSoftwareToTex(dev, pngBytes, pngLen, &pTex);
        }
        if (!pTex) {
            LogPrintf("  [PREVIEW ERR] D3DX+SW failed hr=0x%08X len=%u hdr=%02X%02X%02X%02X\n",
                (unsigned int)hr1, pngLen, pngBytes[0], pngBytes[1], pngBytes[2], pngBytes[3]);
            s_cachedLen = 0; s_cachedHash = 0;
            return false;
        }
        s_cachedTex = pTex;
        s_cachedLen = pngLen;
        s_cachedHash = h;
    }

    const float x0 = 960.0f, y0 = 140.0f;
    const float x1 = 1120.0f, y1 = 300.0f;
    IconPreviewVtx quad[4] = {
        { x0, y0, 0.0f, 0.0f, 0.0f },
        { x1, y0, 0.0f, 1.0f, 0.0f },
        { x0, y1, 0.0f, 0.0f, 1.0f },
        { x1, y1, 0.0f, 1.0f, 1.0f }
    };

    IDirect3DVertexDeclaration9 *prevDecl = NULL;
    IDirect3DVertexShader9 *prevVS = NULL;
    IDirect3DPixelShader9 *prevPS = NULL;
    IDirect3DBaseTexture9 *prevTex = NULL;
    dev->GetVertexDeclaration(&prevDecl);
    dev->GetVertexShader(&prevVS);
    dev->GetPixelShader(&prevPS);
    dev->GetTexture(0, &prevTex);

    dev->SetVertexDeclaration(g_pIconVtxDecl);
    dev->SetVertexShader(g_pIconVS);
    dev->SetPixelShader(g_pIconPS);
    dev->SetTexture(0, s_cachedTex);
    dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);

    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(IconPreviewVtx));

    dev->SetTexture(0, prevTex);
    dev->SetPixelShader(prevPS);
    dev->SetVertexShader(prevVS);
    dev->SetVertexDeclaration(prevDecl);

    if (prevTex)  prevTex->Release();
    if (prevPS)   prevPS->Release();
    if (prevVS)   prevVS->Release();
    if (prevDecl) prevDecl->Release();

    dev->Present(NULL, NULL, NULL, NULL);
    return true;
}
static void WaitButtonRelease() {
    XINPUT_STATE st;
    while (XInputGetState(0, &st) == ERROR_SUCCESS && st.Gamepad.wButtons != 0) Sleep(30);
}

static bool PromptYesNo(const char *title, const char *question) {
    WaitButtonRelease();
    ClearScreen();
    LogPrintf("%s\n\n%s\n\n  A: Yes\n  B: No\n", title, question);
    XINPUT_STATE st;
    while (true) {
        if (XInputGetState(0, &st) == ERROR_SUCCESS) {
            if (st.Gamepad.wButtons & XINPUT_GAMEPAD_A) { WaitButtonRelease(); return true; }
            if (st.Gamepad.wButtons & XINPUT_GAMEPAD_B) { WaitButtonRelease(); return false; }
        }
        Sleep(40);
    }
}

struct QueueItem {
    std::string sourcePath;
    std::string displayName;
    bool deleteAfter;
    std::string customTitle;
    std::vector<unsigned char> customPng;
};
#include "queue_persist.h"

static bool RunAuroraTargetIfPresent() {
    FILE *f = fopen("game:\\target.txt", "r");
    if (!f) return false;

    char srcPath[512] = {0};
    char dstRoot[512] = "Hdd1:\\Content\\0000000000000000";
    int delFlag = 0;
    if (fgets(srcPath, sizeof(srcPath), f)) srcPath[strcspn(srcPath, "\r\n")] = '\0';
    if (fgets(dstRoot, sizeof(dstRoot), f)) dstRoot[strcspn(dstRoot, "\r\n")] = '\0';
    fscanf(f, "%d", &delFlag);
    fclose(f);
    DeleteFileA("game:\\target.txt");

    if (!srcPath[0]) return false;
    ClearScreen();
    LogPrintf("ISO2GOD-360 (Aurora Launch Mode)\nSource: %s\nTarget: %s\n\n", srcPath, dstRoot);
    const char *base = strrchr(srcPath, '\\');
    int rc = ConvertToGodStandalone(srcPath, dstRoot, base ? base + 1 : srcPath, LogPrintf);
    if (rc == 0 && delFlag == 1) {
        LogPrintf("Cleaning up source files...\n");
        DeletePathRecursive(srcPath);
    }
    LogPrintf("\n%s! Press A or B to exit.\n", rc == 0 ? "Conversion Complete" : "Conversion Failed");
    WaitButtonRelease();
    XINPUT_STATE st;
    while (true) {
        if (XInputGetState(0, &st) == ERROR_SUCCESS && (st.Gamepad.wButtons & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B))) break;
        Sleep(50);
    }
    return true;
}

static void InitConsoleWithEmbeddedFont() {
    PVOID pFontData = NULL;
    DWORD cbFontData = 0;
    if (XGetModuleSection(GetModuleHandle(NULL), "font", &pFontData, &cbFontData) && pFontData && cbFontData > 0) {
        HANDLE hf = CreateFileA("game:\\font.xpr", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hf != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(hf, pFontData, cbFontData, &written, NULL);
            CloseHandle(hf);
        }
    }
     g_con.Create("game:\\font.xpr", 0xFF000000, 0xFFFFFFFF); g_pSharedD3DDevice = g_con.GetDevice(); 
}

static std::string FormatIntDec(int val) {
    char tmp[32];
    _snprintf(tmp, sizeof(tmp), "%d", val);
    tmp[sizeof(tmp) - 1] = 0;
    return std::string(tmp);
}

static std::string ExtractGameNameForPatch(const std::string &hdrPath, const std::string &fallbackLabel) {
    FILE *f = fopen(hdrPath.c_str(), "rb");
    if (f) {
        std::vector<unsigned char> hdr(0x1800, 0);
        size_t rd = fread(&hdr.front(), 1, 0x1800, f);
        fclose(f);
        if (rd >= 0x1491) {
            const int offs[] = { 0x411, 0x1691, 0x412, 0x1692, 0x1690, 0x410 };
            for (int i = 0; i < 6; ++i) {
                int bo = offs[i];
                if (bo + 128 > (int)rd) continue;
                std::string s;
                for (int k = 0; k < 64; ++k) {
                    unsigned short ch = ((unsigned short)hdr[bo + k * 2] << 8) | (unsigned short)hdr[bo + k * 2 + 1];
                    if (ch == 0) break;
                    if (ch >= 32 && ch < 127) s += (char)ch;
                }
                while (!s.empty() && s[s.size() - 1] == ' ') s.resize(s.size() - 1);
                if (!s.empty() && _strnicmp(s.c_str(), "Xbox_Game", 9) != 0 && _stricmp(s.c_str(), "Unknown Game") != 0) {
                    return s;
                }
            }
        }
    }
    std::string clean = fallbackLabel;
    const char *prefixes[] = { "[Xbox 360] ", "[OG Xbox] ", "[GOD] ", "[DIR] " };
    for (int p = 0; p < 4; ++p) {
        size_t pl = strlen(prefixes[p]);
        if (_strnicmp(clean.c_str(), prefixes[p], pl) == 0) { clean.erase(0, pl); break; }
    }
    return clean;
}


static std::string ExpandTitleTokenRule(const std::string &token) {
    std::string low;
    for (size_t i = 0; i < token.size(); ++i) {
        char c = token[i];
        low += (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    if (low == "twoc") return "The Wrath of Cortex";
    if (low == "goty") return "Game of the Year";
    if (low == "hd")   return "HD";
    if (low == "ii")   return "II";
    if (low == "iii")  return "III";
    if (low == "iv")   return "IV";
    if (low == "vi")   return "VI";
    if (low == "vii")  return "VII";
    if (low == "viii") return "VIII";
    if (low == "ix")   return "IX";
    if (low == "xi")   return "XI";
    if (low == "xii")  return "XII";
    if (low == "xiii") return "XIII";
    return token;
}

static std::string NormalizePreviewTitle(const std::string &rawTitle) {
    std::string s = rawTitle;
    const char *tags[] = { "(TM)", "(tm)", "(R)", "(r)", "(C)", "(c)", "[TM]", "[tm]", "[R]", "[r]" };
    for (int t = 0; t < 10; ++t) {
        size_t pos = 0;
        while ((pos = s.find(tags[t], pos)) != std::string::npos) {
            s.erase(pos, strlen(tags[t]));
        }
    }
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '_' || s[i] == '.') s[i] = ' ';
    }

    std::string expanded;
    size_t idx = 0;
    while (idx < s.size()) {
        while (idx < s.size() && (s[idx] == ' ' || s[idx] == '\t')) ++idx;
        if (idx >= s.size()) break;
        size_t start = idx;
        while (idx < s.size() && s[idx] != ' ' && s[idx] != '\t') ++idx;
        std::string expTok = ExpandTitleTokenRule(s.substr(start, idx - start));
        if (!expanded.empty()) expanded += ' ';
        expanded += expTok;
    }
    if (expanded.empty()) return rawTitle;

    bool hasUpper = false, hasLower = false;
    for (size_t i = 0; i < expanded.size(); ++i) {
        if (expanded[i] >= 'A' && expanded[i] <= 'Z') hasUpper = true;
        if (expanded[i] >= 'a' && expanded[i] <= 'z') hasLower = true;
    }
    if (hasUpper != hasLower) {
        bool capNext = true;
        for (size_t i = 0; i < expanded.size(); ++i) {
            char c = expanded[i];
            if (c == ' ' || c == ':' || c == '-' || c == '/' || c == '(') {
                capNext = true;
            } else {
                if (capNext && c >= 'a' && c <= 'z') expanded[i] = (char)(c - 'a' + 'A');
                else if (!capNext && c >= 'A' && c <= 'Z') expanded[i] = (char)(c - 'A' + 'a');
                capNext = false;
            }
        }
    }
    return expanded;
}
static bool PromptPatchTitleModeAndEdit(const std::string &hdrPath, const std::string &baseTitle, std::string &outCustomTitle) {
    std::string resolvedTitle = ExtractGameNameForPatch(hdrPath, resolvedTitle);
    std::string autoPreview = NormalizePreviewTitle(baseTitle);
    bool customMode = false;
    WaitButtonRelease();
    for (;;) {
        std::string scr = "\n  ==========================================================\n";
        scr += "  PATCH TITLE MODE: AUTOMATIC vs. CUSTOM\n";
        scr += "  ==========================================================\n\n";
        scr += "  Normalized Title Preview: " + autoPreview + "\n\n";
        if (!customMode) {
            scr += "  \x8F> Automatic Full Title (Cleaned & Expanded)\x9D\n";
            scr += "    Custom Title (Opens On-Screen Keypad)\n\n";
        } else {
            scr += "    Automatic Full Title (Cleaned & Expanded)\n";
            scr += "  \x8F> Custom Title (Opens On-Screen Keypad)\x9D\n\n";
        }
        scr += "  DPad Up/Down: Choose   A: Confirm   B: Cancel\n";
        g_con.ClearNoRender(); g_con.Display(scr.c_str());
        XINPUT_STATE st;
        if (XInputGetState(0, &st) == ERROR_SUCCESS) {
            if (st.Gamepad.wButtons & (XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN)) {
                customMode = !customMode; WaitButtonRelease();
            } else if (st.Gamepad.wButtons & XINPUT_GAMEPAD_A) {
                WaitButtonRelease(); break;
            } else if (st.Gamepad.wButtons & XINPUT_GAMEPAD_B) {
                WaitButtonRelease(); return false;
            }
        }
        Sleep(40);
    }
    if (!customMode) { outCustomTitle = autoPreview; return true; }

    static const char *rows[] = {
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ",
        "abcdefghijklmnopqrstuvwxyz",
        "0123456789:-.,!?&()'/+"
    };
    const int numRows = 3;
    int rIdx = 0, cIdx = 0;
    std::string buf = autoPreview;
    int textPos = (int)buf.size();
    WaitButtonRelease();
    for (;;) {
        if (textPos < 0) textPos = 0;
        if (textPos > (int)buf.size()) textPos = (int)buf.size();
        int rowLen = (int)strlen(rows[rIdx]);
        if (cIdx >= rowLen) cIdx = rowLen - 1;
        char selKey = rows[rIdx][cIdx];

        std::string shownText;
        for (size_t i = 0; i <= buf.size(); ++i) {
            if ((int)i == textPos) shownText += "\x8F|\x9D";
            if (i < buf.size()) shownText += buf[i];
        }

        std::string scr = "\n  ==========================================================\n";
        scr += "  CUSTOM TITLE KEYPAD\n";
        scr += "  ==========================================================\n\n";
        scr += "  Text: [" + shownText + "]\n\n";
        for (int r = 0; r < numRows; ++r) {
            scr += (r == rIdx) ? "  \x8F> \x9D" : "    ";
            for (int c = 0; rows[r][c]; ++c) {
                if (r == rIdx && c == cIdx) {
                    scr += "\x8F["; scr += rows[r][c]; scr += "]\x9D";
                } else {
                    scr += rows[r][c]; scr += " ";
                }
            }
            scr += "\n";
        }
        scr += "\n  Key: \x8F["; scr += selKey; scr += "]\x9D\n";
        scr += "  DPad: Key   LB/RB: Cursor   A: Insert   Y: Space   X: Backspace\n";
        scr += "  Start: Save Title   B: Cancel\n";
        g_con.ClearNoRender(); g_con.Display(scr.c_str());
        XINPUT_STATE st;
        if (XInputGetState(0, &st) == ERROR_SUCCESS) {
            WORD b = st.Gamepad.wButtons;
            if (b & XINPUT_GAMEPAD_DPAD_UP) {
                rIdx = (rIdx + numRows - 1) % numRows;
                if (cIdx >= (int)strlen(rows[rIdx])) cIdx = (int)strlen(rows[rIdx]) - 1;
                WaitButtonRelease();
            } else if (b & XINPUT_GAMEPAD_DPAD_DOWN) {
                rIdx = (rIdx + 1) % numRows;
                if (cIdx >= (int)strlen(rows[rIdx])) cIdx = (int)strlen(rows[rIdx]) - 1;
                WaitButtonRelease();
            } else if (b & XINPUT_GAMEPAD_DPAD_LEFT) {
                cIdx = (cIdx + rowLen - 1) % rowLen;
                WaitButtonRelease();
            } else if (b & XINPUT_GAMEPAD_DPAD_RIGHT) {
                cIdx = (cIdx + 1) % rowLen;
                WaitButtonRelease();
            } else if (b & XINPUT_GAMEPAD_LEFT_SHOULDER) {
                if (textPos > 0) --textPos;
                WaitButtonRelease();
            } else if (b & XINPUT_GAMEPAD_RIGHT_SHOULDER) {
                if (textPos < (int)buf.size()) ++textPos;
                WaitButtonRelease();
            } else if (b & XINPUT_GAMEPAD_A) {
                if (buf.size() < 63) {
                    buf.insert(buf.begin() + textPos, selKey);
                    ++textPos;
                }
                WaitButtonRelease();
            } else if (b & XINPUT_GAMEPAD_Y) {
                if (buf.size() < 63) {
                    buf.insert(buf.begin() + textPos, ' ');
                    ++textPos;
                }
                WaitButtonRelease();
            } else if (b & XINPUT_GAMEPAD_X) {
                if (!buf.empty() && textPos > 0) {
                    buf.erase(buf.begin() + textPos - 1);
                    --textPos;
                }
                WaitButtonRelease();
            } else if (b & XINPUT_GAMEPAD_START) {
                WaitButtonRelease();
                while (!buf.empty() && buf[buf.size() - 1] == ' ') buf.resize(buf.size() - 1);
                if (!buf.empty()) { outCustomTitle = buf; return true; }
            } else if (b & XINPUT_GAMEPAD_B) {
                WaitButtonRelease(); return false;
            }
        }
        Sleep(40);
    }
}
static std::string ReadGodDisplayName(const unsigned char *hdr, size_t len, const char *fallbackId) {
    std::string name;
    if (len >= 0x1712) {
        for (int o = 0; o < 2 && name.empty(); ++o) {
            int baseOff = (o == 0) ? 0x411 : 0x1691;
            bool isLE = (hdr[baseOff] != 0 && hdr[baseOff + 1] == 0);
            for (int k = 0; k < 64; ++k) {
                unsigned short ch = isLE
                    ? ((unsigned short)hdr[baseOff + k * 2] | ((unsigned short)hdr[baseOff + k * 2 + 1] << 8))
                    : (((unsigned short)hdr[baseOff + k * 2] << 8) | (unsigned short)hdr[baseOff + k * 2 + 1]);
                if (ch == 0) break;
                if (ch >= 32 && ch < 127) name += (char)ch;
            }
            while (!name.empty() && name[name.size() - 1] == ' ') name.resize(name.size() - 1);
        }
    }
    return name.empty() ? std::string(fallbackId) : name;
}

static void ScanInstalledGodTitles(const char *driveRoot, std::vector<std::string> &labels, std::vector<std::string> &paths, std::vector<bool> &isDir) {
    struct TitleEntry { std::string label; std::string path; };
    std::vector<TitleEntry> found;
    std::string base = std::string(driveRoot) + "Content\\0000000000000000\\";
    WIN32_FIND_DATAA fdTid;
    HANDLE hTid = FindFirstFileA((base + "*").c_str(), &fdTid);
    if (hTid == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fdTid.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fdTid.cFileName[0] == '.') continue;
        const char *subTypes[] = { "00005000", "00007000" };
        for (int t = 0; t < 2; ++t) {
            std::string subDir = base + fdTid.cFileName + "\\" + subTypes[t] + "\\";
            WIN32_FIND_DATAA fdCon;
            HANDLE hCon = FindFirstFileA((subDir + "*").c_str(), &fdCon);
            if (hCon == INVALID_HANDLE_VALUE) continue;
            do {
                if (fdCon.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                if (fdCon.nFileSizeHigh != 0 || fdCon.nFileSizeLow != 0xB000) continue;
                std::string hdrPath = subDir + fdCon.cFileName;
                if (GetFileAttributesA((hdrPath + ".data").c_str()) == INVALID_FILE_ATTRIBUTES) continue;
                FILE *f = fopen(hdrPath.c_str(), "rb");
                if (!f) continue;
                std::vector<unsigned char> hdr(0x1800, 0);
                size_t rd = fread(&hdr.front(), 1, 0x1800, f);
                fclose(f);
                if (rd < 0x1712 || (memcmp(&hdr.front(), "LIVE", 4) != 0 && memcmp(&hdr.front(), "CON ", 4) != 0 && memcmp(&hdr.front(), "PIRS", 4) != 0)) continue;
                TitleEntry te;
                te.label = std::string(t == 0 ? "[OG Xbox] " : "[Xbox 360] ") + ReadGodDisplayName(&hdr.front(), rd, fdTid.cFileName);
                te.path = hdrPath;
                found.push_back(te);
            } while (FindNextFileA(hCon, &fdCon));
            FindClose(hCon);
        }
    } while (FindNextFileA(hTid, &fdTid));
    FindClose(hTid);
    for (size_t i = 0; i < found.size(); ++i) {
        for (size_t j = i + 1; j < found.size(); ++j) {
            if (_stricmp(found[j].label.c_str(), found[i].label.c_str()) < 0) { TitleEntry tmp = found[i]; found[i] = found[j]; found[j] = tmp; }
        }
    }
    for (size_t i = 0; i < found.size(); ++i) { labels.push_back(found[i].label); paths.push_back(found[i].path); isDir.push_back(false); }
}

static int g_saverStyle = 0; // 0=Confetti->Matrix, 1=Confetti, 2=Matrix, 3=Starfield
static int g_saverColor = 0; // 0=Rainbow, 1=Green, 2=Cyan, 3=Gold, 4=Red, 5=White
static void LoadSaverSettings() { FILE *f = fopen("game:\\screensaver.ini", "r"); if (f) { fscanf(f, "%d %d", &g_saverStyle, &g_saverColor); fclose(f); } }
static void SaveSaverSettings() { FILE *f = fopen("game:\\screensaver.ini", "w"); if (f) { fprintf(f, "%d %d\n", g_saverStyle, g_saverColor); fclose(f); } }
static char GetSaverCol(int t, int idx, DWORD s) {
    const char *rb = "\x81\x90\x8D\x8F\x9D";
    if (t == 1) return idx == 0 ? '\x9D' : '\x81';
    if (t == 2) return idx == 0 ? '\x9D' : '\x8F';
    if (t == 3) return idx == 0 ? '\x9D' : '\x90';
    if (t == 4) return idx == 0 ? '\x9D' : '\x8D';
    if (t == 5) return '\x9D';
    return rb[(idx + (int)(s & 7)) % 5];
}
static void ShowSaveDataNeededAlert() {
    if (g_needSaveTitles.empty()) return;
    FILE *nf = fopen("game:\\needs_savedata.txt", "w");
    std::string scr = "\n  \x90==========================================================\x9D\n";
    scr += "  \x8D[ACTION NEEDED] MISSING NXE ICONS / TITLES:\x9D\n";
    scr += "  \x90==========================================================\x9D\n\n";
    for (size_t k = 0; k < g_needSaveTitles.size(); ++k) {
        if (nf) fprintf(nf, "%s\n", g_needSaveTitles[k].c_str());
        if (k < 12) { scr += "    - "; scr += g_needSaveTitles[k]; scr += "\n"; }
    }
    if (nf) fclose(nf);
    if (g_needSaveTitles.size() > 12) scr += "    ... (full list saved to game:\\needs_savedata.txt)\n";
    scr += "\n  \x81No save data found for icon/title extraction on these items.\x9D\n  \x8DLaunch each listed game once to generate save data, then re-patch!\x9D\n";
    scr += "\n  \x8FPress A to continue...\x9D\n";
    g_needSaveTitles.clear();
    WaitButtonRelease();
    g_con.ClearNoRender(); g_con.Display(scr.c_str());
    XINPUT_STATE st;
    for (;;) {
        ZeroMemory(&st, sizeof(st));
        if (XInputGetState(0, &st) == ERROR_SUCCESS && (st.Gamepad.wButtons & XINPUT_GAMEPAD_A)) { WaitButtonRelease(); break; }
        Sleep(50);
    }
}
static void ShowRainbowCelebration(const char *headline, const char *detail, bool forceMinConfetti = true) {
    WaitButtonRelease();
    const int W = 58, H = 16; DWORD startTick = GetTickCount(), seed = GetTickCount();
    const char *cGlyphs = "*+o.#~*", *mGlyphs = "0123456789ABCDEFXYZ#$%@*+=:<>";
    int numMG = (int)strlen(mGlyphs), burst = 0;
    struct Pt { int x, y, vx, vy, c, g, l; }; std::vector<Pt> pts(36);
    for (size_t i = 0; i < pts.size(); ++i) { seed = seed * 1664525U + 1013904223U; pts[i].x = (int)((seed >> 8) % W); pts[i].y = (int)((seed >> 16) % H); pts[i].vx = (i % 5 == 0) ? 1 : (i % 5 == 1 ? -1 : 0); pts[i].vy = 1; pts[i].c = (int)(i % 5); pts[i].g = (int)(i % 7); pts[i].l = 12; }
    std::vector<int> hy(W, 0), tl(W, 4), sp(W, 1), tk(W, 0);
    for (int c = 0; c < W; ++c) { seed = seed * 1664525U + 1013904223U; hy[c] = (int)((seed >> 8) % H); tl[c] = 3 + (int)((seed >> 16) % 7); sp[c] = 1 + (int)((seed >> 24) % 2); }
    XINPUT_STATE st;
    for (;;) {
        ZeroMemory(&st, sizeof(st));
        if (XInputGetState(0, &st) == ERROR_SUCCESS && (st.Gamepad.wButtons != 0 || abs(st.Gamepad.sThumbLX) > 16000 || abs(st.Gamepad.sThumbLY) > 16000)) { WaitButtonRelease(); return; }
        bool inRainbowIntro = forceMinConfetti && ((GetTickCount() - startTick) < 60000U);
        int stNow = inRainbowIntro ? 0 : g_saverStyle;
        int colNow = inRainbowIntro ? 0 : g_saverColor;
        std::vector<std::string> grid(H, std::string(W, ' ')), cg(H, std::string(W, '\x9D'));
        if (stNow == 0) {
            if (++burst % 14 == 0) { seed = seed * 1664525U + 1013904223U; int bx = 6 + (int)((seed >> 8) % (W - 12)), by = (burst % 28 == 0) ? 2 : (H - 3); int dx[] = { -2,0,2,-2,2,-1,0,1 }, dy[] = { -1,-1,-1,0,0,1,1,1 }; for (int k = 0; k < 8; ++k) { size_t idx = (size_t)((burst + k) % pts.size()); pts[idx].x = bx; pts[idx].y = by; pts[idx].vx = dx[k]; pts[idx].vy = dy[k]; pts[idx].c = (burst + k) % 5; pts[idx].g = k % 7; pts[idx].l = 8; } }
            for (size_t i = 0; i < pts.size(); ++i) { if (pts[i].y >= 0 && pts[i].y < H && pts[i].x >= 0 && pts[i].x < W) { grid[pts[i].y][pts[i].x] = cGlyphs[pts[i].g]; cg[pts[i].y][pts[i].x] = GetSaverCol(colNow, pts[i].c, (DWORD)i); } pts[i].x = (pts[i].x + pts[i].vx + W) % W; pts[i].y += pts[i].vy; if (--pts[i].l <= 0 || pts[i].y >= H || pts[i].y < 0) { seed = seed * 1664525U + 1013904223U; pts[i].x = (int)((seed >> 8) % W); pts[i].y = 0; pts[i].vx = (i % 3 == 0) ? 1 : (i % 3 == 1 ? -1 : 0); pts[i].vy = 1; pts[i].c = (pts[i].c + 1) % 5; pts[i].l = 18; } }
        } else if (stNow == 1) {
            for (int c = 0; c < W; ++c) { for (int r = 0; r < H; ++r) { int d = hy[c] - r; if (d < 0) d += H; if (d == 0) { seed = seed * 1664525U + 1013904223U; grid[r][c] = mGlyphs[(seed >> 12) % numMG]; cg[r][c] = GetSaverCol(colNow, 0, c); } else if (d < tl[c]) { grid[r][c] = mGlyphs[(c * 7 + r * 13 + hy[c]) % numMG]; cg[r][c] = GetSaverCol(colNow, 1, c + r); } } if (++tk[c] >= sp[c]) { tk[c] = 0; hy[c] = (hy[c] + 1) % H; } }
        } else {
            for (size_t i = 0; i < pts.size(); ++i) { int cx = W / 2, cy = H / 2, dx = pts[i].x - cx, dy = pts[i].y - cy; if (!dx && !dy) dx = 1; pts[i].x += (dx > 0 ? 1 : (dx < 0 ? -1 : 0)) * (abs(dx) > 14 ? 2 : 1); pts[i].y += (dy > 0 ? 1 : (dy < 0 ? -1 : 0)); if (pts[i].x < 0 || pts[i].x >= W || pts[i].y < 0 || pts[i].y >= H) { seed = seed * 1664525U + 1013904223U; pts[i].x = cx - 4 + (int)((seed >> 8) % 9); pts[i].y = cy - 2 + (int)((seed >> 16) % 5); } grid[pts[i].y][pts[i].x] = abs(pts[i].x - cx) > 16 ? '*' : '.'; cg[pts[i].y][pts[i].x] = GetSaverCol(colNow, (int)(i % 5), (DWORD)i); }
        }
        for (int r = 5; r <= 11; ++r) for (int c = 3; c <= W - 4; ++c) grid[r][c] = ' ';
        std::string frame; frame.reserve(1200);
        for (int r = 0; r < H; ++r) {
            if (r == 5 || r == 11) { frame += "   \x90==================================================\x9D\n"; continue; }
            if (r == 6) { char b[96]; _snprintf(b, sizeof(b), "   \x81  %-46.46s  \x9D\n", headline); frame += b; continue; }
            if (r == 8) { char b[96]; _snprintf(b, sizeof(b), "   \x9D  %-46.46s  \x9D\n", detail); frame += b; continue; }
            if (r == 10) { frame += "   \x8F  Press any button or move stick to continue... \x9D\n"; continue; }
            char lc = '\x9D';
            for (int c = 0; c < W; ++c) { if (grid[r][c] != ' ' && cg[r][c] != lc) { frame += cg[r][c]; lc = cg[r][c]; } frame += grid[r][c]; }
            if (lc != '\x9D') frame += "\x9D";
            frame += "\n";
        }
        if (frame.size() > 1250) frame.resize(1250);
        g_con.ClearNoRender(); g_con.Display(frame.c_str()); Sleep(95);
    }
}

static void ShowScreensaverSettingsMenu() {
    const char *sNames[] = { "Confetti", "Matrix Digital Rain", "Starfield Warp" };
    const char *cNames[] = { "Rainbow", "Matrix Green", "Cyber Cyan", "Solar Gold", "Crimson Red", "Pure White" };
    WaitButtonRelease(); WORD prev = 0; XINPUT_STATE st;
    for (;;) {
        char buf[512]; _snprintf(buf, sizeof(buf), "OmniConvert360 - Screensaver Settings\n=====================================\n(Success screen always shows 1 min Rainbow Confetti first)\n\n  \x90" "Style [LB/RB]:\x9D  %s\n  \x90" "Color [Y]:\x9D      %s\n\n  \x8F" "[X]\x9D Preview Selected Screensaver\n  \x81" "[A/B]\x9D Save & Return\n", sNames[g_saverStyle % 3], cNames[g_saverColor % 6]);
        g_con.ClearNoRender(); g_con.Display(buf);
        ZeroMemory(&st, sizeof(st)); WORD btn = (XInputGetState(0, &st) == ERROR_SUCCESS) ? st.Gamepad.wButtons : 0; WORD prs = btn & ~prev; prev = btn;
        if (prs & (XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_DPAD_LEFT)) g_saverStyle = (g_saverStyle + 2) % 3;
        if (prs & (XINPUT_GAMEPAD_RIGHT_SHOULDER | XINPUT_GAMEPAD_DPAD_RIGHT)) g_saverStyle = (g_saverStyle + 1) % 3;
        if (prs & (XINPUT_GAMEPAD_Y | XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN)) g_saverColor = (g_saverColor + 1) % 6;
        if (prs & XINPUT_GAMEPAD_X) { ShowRainbowCelebration("SCREENSAVER PREVIEW", sNames[g_saverStyle % 3], false); prev = 0; }
        if (prs & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B)) { SaveSaverSettings(); WaitButtonRelease(); return; }
        Sleep(40);
    }
}
int main() {
    MountDrives();
    InitConsoleWithEmbeddedFont();
    if (RunAuroraTargetIfPresent()) return 0;

    AppFolders cfg;
    LoadAppFolders(cfg);
    {
        std::vector<QueueItem> savedQ; std::vector<bool> savedDone; std::string savedDrive; int savedMode = 0;
        if (LoadSavedQueue(savedQ, savedDone, savedDrive, savedMode)) {
            size_t doneCnt = 0; for (size_t i = 0; i < savedDone.size(); ++i) if (savedDone[i]) doneCnt++;
            std::vector<char> msg(256, 0); _snprintf(&msg.front(), 256, "Interrupted queue (%u/%u done). Resume?", (unsigned int)doneCnt, (unsigned int)savedQ.size());
            if (PromptYesNo("Resume Previous Queue?", &msg.front())) {
                ExecuteConversionBatch(savedQ, savedDone, savedDrive.c_str(), savedMode, cfg);
                ShowSaveDataNeededAlert(); ShowRainbowCelebration("RESUMED QUEUE FINISHED!", "Press any button to return to OmniConvert360.");
            } else DeleteFileA(QUEUE_STATE_FILE);
        }
    }

    std::vector<std::string> pathStack;
    std::vector<QueueItem> queue;
    int destDriveIdx = 0, outMode = 0, presetIdx = 0;
    const char *destDrives[] = { "Hdd1:\\", "Usb0:\\" };
    const char *modeNames[] = { "GOD (00007000 / 00005000)", "Extracted Folder (GAMES/XGAMES)", "XISO (.iso)", "Multi-Part ZIP (.zip.001)", "Fix GOD Names & Icons" };
    int selected = 0; WORD prevButtons = 0;
    std::vector<std::string> labels, paths; std::vector<bool> isDir;
    bool dirDirty = true;

    while (true) {
        if (dirDirty) {
            labels.clear(); paths.clear(); isDir.clear();
            if (outMode == 4) {
                ScanInstalledGodTitles(destDrives[destDriveIdx], labels, paths, isDir);
            } else if (pathStack.empty()) {
                MountOpticalDrive();
                const char *roots[] = { "Hdd1:\\", "Usb0:\\", "Usb1:\\", "Cdrom0:\\" };
                for (int r = 0; r < 4; ++r) if (GetFileAttributesA(roots[r]) != INVALID_FILE_ATTRIBUTES) { labels.push_back(std::string("[Drive] ") + roots[r]); paths.push_back(roots[r]); isDir.push_back(true); }
            } else {
                std::string cur = pathStack.back();
                std::string pat = cur + (cur[cur.size() - 1] == '\\' ? "*" : "\\*");
                WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(pat.c_str(), &fd);
                if (h != INVALID_HANDLE_VALUE) {
                    do {
                        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
                        std::string child = cur + (cur[cur.size() - 1] == '\\' ? "" : "\\") + fd.cFileName;
                        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                            std::string dirLabel = std::string("[DIR] ") + fd.cFileName;
                            const char *subs[] = { "\\00005000\\*", "\\00007000\\*" };
                            for (int s = 0; s < 2; ++s) {
                                WIN32_FIND_DATAA fdc; HANDLE hc = FindFirstFileA((child + subs[s]).c_str(), &fdc);
                                if (hc != INVALID_HANDLE_VALUE) {
                                    do {
                                        if (!(fdc.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fdc.nFileSizeLow == 0xB000) {
                                            std::string hp = child + (s == 0 ? "\\00005000\\" : "\\00007000\\") + fdc.cFileName;
                                            FILE *hf = fopen(hp.c_str(), "rb");
                                            if (hf) { std::vector<unsigned char> hb(0x1800, 0); size_t hr = fread(&hb.front(), 1, 0x1800, hf); fclose(hf); if (hr >= 0x1712) { dirLabel = std::string(s == 0 ? "[OG Xbox] " : "[Xbox 360] ") + ReadGodDisplayName(&hb.front(), hr, fd.cFileName); break; } }
                                        }
                                    } while (FindNextFileA(hc, &fdc)); FindClose(hc);
                                }
                            }
                            labels.push_back(dirLabel); paths.push_back(child); isDir.push_back(true);
                        }
                        else {
                            size_t len = strlen(fd.cFileName);
                            bool isIso = (len > 4 && _stricmp(fd.cFileName + len - 4, ".iso") == 0) || (len > 8 && _stricmp(fd.cFileName + len - 8, ".iso.001") == 0);
                            bool isGod = (fd.nFileSizeHigh == 0 && fd.nFileSizeLow == 0xB000 && GetFileAttributesA((child + ".data").c_str()) != INVALID_FILE_ATTRIBUTES);
                            if (isIso) { labels.push_back(std::string("[ISO] ") + fd.cFileName); paths.push_back(child); isDir.push_back(false); }
                            else if (IsSupportedArchiveFile(fd.cFileName)) { labels.push_back(std::string("[ARC] ") + fd.cFileName); paths.push_back(child); isDir.push_back(false); }
                            else if (isGod) { labels.push_back(std::string("[GOD] ") + fd.cFileName); paths.push_back(child); isDir.push_back(false); }
                        }
                    } while (FindNextFileA(h, &fd)); FindClose(h);
                }
            }
            dirDirty = false;
        }
        if (selected >= (int)labels.size()) selected = labels.empty() ? 0 : (int)labels.size() - 1;
        if (selected < 0) selected = 0;

        char hdrBuf[1024];
        _snprintf(hdrBuf, sizeof(hdrBuf), "OmniConvert360 All-in-One Converter | Queued: %u\nMode [LB/RB]: %s\n\x90" "Dest [Y]:\x9D" " %s\nBrowse: %s\n\n",
                  (unsigned int)queue.size(), modeNames[outMode], destDrives[destDriveIdx], pathStack.empty() ? "Select Source Drive" : pathStack.back().c_str());
        std::string frame = hdrBuf;
        if (labels.empty()) frame += "  (No folders, .iso, or GOD headers here)\n";
        else {
            int start = selected > 9 ? selected - 9 : 0, end = std::min<int>((int)labels.size(), start + 13);
            for (int i = start; i < end; ++i) { if (i == selected) { frame += "\x8F> "; frame += labels[i]; frame += "\x9D\n"; } else { frame += "  "; frame += labels[i]; frame += "\n"; } }
        }
        char ftrBuf[512];
        _snprintf(ftrBuf, sizeof(ftrBuf), "\n\x81" "A: Open/Queue\x9D" "  \x8F" "X: Folder\x9D" "  \x81" "START: Go (%u)\x9D" "  \x90" "BACK: Saver\x9D" "  \x8D" "B: Back\x9D" "\n", (unsigned int)queue.size());
        frame += ftrBuf;
        g_con.ClearNoRender();
        g_con.Display(frame.c_str());

        XINPUT_STATE st; DWORD idleStart = GetTickCount();
        while (true) {
            ZeroMemory(&st, sizeof(st));
            WORD btn = (XInputGetState(0, &st) == ERROR_SUCCESS) ? st.Gamepad.wButtons : 0;
            WORD prs = btn & ~prevButtons; prevButtons = btn;
            if (prs & XINPUT_GAMEPAD_DPAD_UP && !labels.empty()) { selected = (selected - 1 + (int)labels.size()) % (int)labels.size(); break; }
            if (prs & XINPUT_GAMEPAD_DPAD_DOWN && !labels.empty()) { selected = (selected + 1) % (int)labels.size(); break; }
            if (st.Gamepad.bLeftTrigger > 120 && !labels.empty()) { selected = (selected >= 10) ? (selected - 10) : 0; Sleep(110); break; }
            if (st.Gamepad.bRightTrigger > 120 && !labels.empty()) { selected = (selected + 10 < (int)labels.size()) ? (selected + 10) : ((int)labels.size() - 1); Sleep(110); break; }
            if (prs & XINPUT_GAMEPAD_LEFT_SHOULDER) { outMode = (outMode + 4) % 5; dirDirty = true; break; }
            if (prs & XINPUT_GAMEPAD_RIGHT_SHOULDER) { outMode = (outMode + 1) % 5; dirDirty = true; break; }
            if (prs & XINPUT_GAMEPAD_Y) { destDriveIdx = 1 - destDriveIdx; dirDirty = true; break; }
            if (prs & XINPUT_GAMEPAD_BACK) { ShowScreensaverSettingsMenu(); dirDirty = true; break; }
            if (btn != 0 || abs(st.Gamepad.sThumbLX) > 16000 || abs(st.Gamepad.sThumbLY) > 16000 || st.Gamepad.bLeftTrigger > 60 || st.Gamepad.bRightTrigger > 60) idleStart = GetTickCount();
            else if ((GetTickCount() - idleStart) > 60000U) { ShowRainbowCelebration("OMNICONVERT360 IDLE", "Move stick or press any button to wake.", false); dirDirty = true; break; }

            if (prs & XINPUT_GAMEPAD_B) { if (pathStack.empty()) return 0; pathStack.pop_back(); selected = 0; dirDirty = true; break; }
            if (!labels.empty() && ((prs & XINPUT_GAMEPAD_A) || (!pathStack.empty() && isDir[selected] && (prs & XINPUT_GAMEPAD_X)))) {
                bool queueFolder = (prs & XINPUT_GAMEPAD_X) != 0;
                bool isCdrom = (_strnicmp(paths[selected].c_str(), "Cdrom0", 6) == 0);
                if (isDir[selected] && !queueFolder && !isCdrom) { pathStack.push_back(paths[selected]); selected = 0; dirDirty = true; break; }
                const char *nm = strrchr(paths[selected].c_str(), '\\');
                std::string disp = isCdrom ? "Xbox Optical Disc (Cdrom0)" : (nm && *(nm + 1) ? (nm + 1) : paths[selected]);
                QueueItem qi;
                qi.sourcePath = paths[selected];
                qi.displayName = disp;
                qi.deleteAfter = false;
                if (outMode == 4) {
                    std::string chosenCustom;
                    std::string baseTitle = ExtractGameNameForPatch(qi.sourcePath, qi.displayName); if (!PromptPatchTitleModeAndEdit(qi.sourcePath, baseTitle, chosenCustom)) break;
                    qi.customTitle = chosenCustom;
                    if (!chosenCustom.empty()) qi.displayName = chosenCustom;
                    bool clearIconFirst = false;

                    int forceSaveScan = 0;
                    {
                        int clrSel = 0;
                        WaitButtonRelease();
                        for (;;) {
                            std::string cscr = "\n  ==========================================================\n";
                            cscr += "  HEADER ICON REFRESH MODE\n";
                            cscr += "  ==========================================================\n\n";
                            cscr += (clrSel == 0) ? "  \x8F> Keep / Refresh Normally\x9D\n" : "    Keep / Refresh Normally\n";
                            cscr += (clrSel == 1) ? "  \x8F> Clear Icon Data From Header (Force Refresh)\x9D\n" : "    Clear Icon Data From Header (Force Refresh)\n";
                            cscr += (clrSel == 2) ? "  \x8F> Force Scan Matching Save Data (Auto-Match)\x9D\n" : "    Force Scan Matching Save Data (Auto-Match)\n";
                            cscr += "\n  DPad Up/Down: Choose   A: Confirm   B: Back\n";
                            g_con.ClearNoRender(); g_con.Display(cscr.c_str());
                            XINPUT_STATE cst;
                            if (XInputGetState(0, &cst) == ERROR_SUCCESS) {
                                if (cst.Gamepad.wButtons & XINPUT_GAMEPAD_DPAD_UP) { clrSel = (clrSel + 2) % 3; WaitButtonRelease(); }
                                else if (cst.Gamepad.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) { clrSel = (clrSel + 1) % 3; WaitButtonRelease(); }
                                else if (cst.Gamepad.wButtons & XINPUT_GAMEPAD_A) { clearIconFirst = (clrSel == 1); forceSaveScan = (clrSel == 2) ? 1 : 0; WaitButtonRelease(); break; }
                                else if (cst.Gamepad.wButtons & XINPUT_GAMEPAD_B) { WaitButtonRelease(); break; }
                            }
                            Sleep(40);
                        }
                    }
                    if (clearIconFirst) {
                        ClearGodStorageIcon(qi.sourcePath.c_str(), NULL);
                    }
                    GodIconChoice *choices = new GodIconChoice[12];
                    memset(choices, 0, sizeof(GodIconChoice) * 12);
                    LogPrintf("\n  Searching for icons... (This may take a minute)\n");
                    int nChoices = CollectGodIconCandidatesEx(qi.sourcePath.c_str(), choices, 12, forceSaveScan); for (int si = 0; si < nChoices; ++si) { char stagedPath[260] = {0}; StageIconCandidateToTemp(si, choices[si].png, choices[si].pngLen, stagedPath, sizeof(stagedPath)); } LogPrintf("  Icon candidates found: %d\n", nChoices);
                    if (nChoices >= 1) {
                        int pickIdx = 0;
                        int loadedPickIdx = -1;
                        bool needRedraw = true;
                        bool cancelled = false;
                        std::vector<unsigned char> activePng;
                        WaitButtonRelease();
                        for (;;) {
                            if (loadedPickIdx != pickIdx) {
                                activePng.clear();
                                if (choices[pickIdx].pngLen >= 16) {
                                    activePng.assign(choices[pickIdx].png, choices[pickIdx].png + choices[pickIdx].pngLen);
                                }
                                loadedPickIdx = pickIdx;
                                needRedraw = true;
                            }
                            if (needRedraw) {
                                std::string pscr = "\n  ==========================================================\n";
                                pscr += (nChoices == 1) ? "  REVIEW DISCOVERED ICON\n" : "  SELECT DISCOVERED ICON\n";
                                pscr += "  ==========================================================\n\n";
                                for (int ic = 0; ic < nChoices; ++ic) {
                                    pscr += (ic == pickIdx) ? "  \x8F> " : "    ";
                                    char cInfo[96]; _snprintf(cInfo, sizeof(cInfo), "%s (%u bytes)", choices[ic].label, choices[ic].pngLen); pscr += cInfo;
                                    if (ic == pickIdx) pscr += "\x9D";
                                    pscr += "\n";
                                }
                                pscr += "\n  DPad Up/Down: Choose   A: Use Icon   B: Cancel / Back\n";
                                g_con.ClearNoRender();
                                g_con.Display(pscr.c_str());
                                if (!activePng.empty()) {
                                    DrawCombinedIconPreview(&activePng[0], (unsigned int)activePng.size());
                                }
                                needRedraw = false;
                            }
                            XINPUT_STATE ist;
                            if (XInputGetState(0, &ist) == ERROR_SUCCESS) {
                                if (ist.Gamepad.wButtons & XINPUT_GAMEPAD_DPAD_UP) { pickIdx = (pickIdx + nChoices - 1) % nChoices; WaitButtonRelease(); }
                                else if (ist.Gamepad.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) { pickIdx = (pickIdx + 1) % nChoices; WaitButtonRelease(); }
                                else if (ist.Gamepad.wButtons & XINPUT_GAMEPAD_A) {
                                    if (!activePng.empty()) qi.customPng = activePng;
                                    else qi.customPng.assign(choices[pickIdx].png, choices[pickIdx].png + choices[pickIdx].pngLen);
                                    WaitButtonRelease(); break;
                                }
                                else if (ist.Gamepad.wButtons & XINPUT_GAMEPAD_B) { cancelled = true; WaitButtonRelease(); break; }
                            }
                            Sleep(40);
                        }
                        if (cancelled) {
                            delete[] choices;
                            CleanupStagedIconTempFiles();
                            break;
                        }
                    }
                    delete[] choices;
                    CleanupStagedIconTempFiles();
                }
                qi.deleteAfter = (outMode == 4 || isCdrom) ? false : PromptYesNo(qi.displayName.c_str(), "Delete original source after converting?");
                queue.push_back(qi);
                WriteQueueStateFile(queue, std::vector<bool>(queue.size(), false), destDrives[destDriveIdx], outMode);
                break;
            }
            if ((prs & XINPUT_GAMEPAD_START) && !queue.empty()) {
                std::vector<bool> completed(queue.size(), false);
                ExecuteConversionBatch(queue, completed, destDrives[destDriveIdx], outMode, cfg);
                queue.clear();
                ShowSaveDataNeededAlert();
                ShowRainbowCelebration("ALL QUEUED ITEMS FINISHED!", "Press any button to return to OmniConvert360.");
                dirDirty = true; break;
                while (true) { if (XInputGetState(0, &st) == ERROR_SUCCESS) { if (st.Gamepad.wButtons & XINPUT_GAMEPAD_A) break; if (st.Gamepad.wButtons & XINPUT_GAMEPAD_B) return 0; } Sleep(40); }
                WaitButtonRelease(); break;
            }
            Sleep(40);
        }
    }
}


















