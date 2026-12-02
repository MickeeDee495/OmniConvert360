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

static bool g_logAtLineStart = true;

void LogPrintf(const char *fmt, ...) {
    char buf[2048];
    va_list args;
    va_start(args, fmt);
    _vsnprintf(buf, sizeof(buf) - 1, fmt, args);
    buf[sizeof(buf) - 1] = '\0';
    va_end(args);
    FILE *lf = fopen("game:\\omniconvert_log.txt", "a");
    if (lf) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        char ts[32];
        _snprintf(ts, sizeof(ts), "[%04u-%02u-%02u %02u:%02u:%02u] ",
                  (unsigned int)st.wYear, (unsigned int)st.wMonth, (unsigned int)st.wDay,
                  (unsigned int)st.wHour, (unsigned int)st.wMinute, (unsigned int)st.wSecond);
        for (const char *p = buf; *p; ++p) {
            unsigned char ch = (unsigned char)*p;
            if (ch >= 0x80 && ch <= 0x9F) continue; // Strip console color escape codes from file log
            if (g_logAtLineStart && ch != '\n' && ch != '\r') {
                fputs(ts, lf);
                g_logAtLineStart = false;
            }
            fputc(ch, lf);
            if (ch == '\n') g_logAtLineStart = true;
        }
        fclose(lf);
    }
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
    int itemMode;
    std::string customTitle;
    std::vector<unsigned char> customPng;
    QueueItem() : deleteAfter(false), itemMode(-1) {}
};
#include "queue_persist.h"

static bool RunAuroraTargetIfPresent() {
    FILE *f = fopen("game:\\target.txt", "r");
    if (!f) return false;

    char srcPath[512] = {0};
    char dstRoot[512] = "Hdd1:\\";
    char line3[64] = {0};
    char line4[64] = {0};
    int delFlag = 0;
    int outMode = 0; // 0=GOD, 1=Folder, 2=XISO, 3=Multi-Part ZIP
    if (fgets(srcPath, sizeof(srcPath), f)) srcPath[strcspn(srcPath, "\r\n")] = '\0';
    if (fgets(dstRoot, sizeof(dstRoot), f)) dstRoot[strcspn(dstRoot, "\r\n")] = '\0';
    if (fgets(line3, sizeof(line3), f)) delFlag = atoi(line3);
    if (fgets(line4, sizeof(line4), f)) outMode = atoi(line4);
    fclose(f);
    DeleteFileA("game:\\target.txt");

    if (!srcPath[0]) return false;
    if (outMode < 0 || outMode > 3) outMode = 0;
    // Normalize destination drive root (accepts both "Hdd1:\" and legacy "Hdd1:\Content\0000000000000000")
    std::string destDrive = "Hdd1:\\";
    if (dstRoot[0]) {
        const char *colon = strchr(dstRoot, ':');
        if (colon) destDrive = std::string(dstRoot, (size_t)(colon - dstRoot + 1)) + "\\";
        else destDrive = dstRoot;
    }

    const char *mNames[] = { "GOD", "Extracted Folder", "XISO", "Multi-Part ZIP" };
    AppFolders cfg;
    LoadAppFolders(cfg);
    ClearScreen();
    LogPrintf("OmniConvert360 v3.0 (Aurora Launch Mode)\nSource: %s\nDest  : %s\nMode  : %s\n\n",
              srcPath, destDrive.c_str(), mNames[outMode]);

    const char *base = strrchr(srcPath, '\\');
    std::string disp = (base && *(base + 1)) ? std::string(base + 1) : std::string(srcPath);
    QueueItem qi;
    qi.sourcePath = srcPath;
    qi.displayName = disp;
    qi.deleteAfter = (delFlag == 1 && _strnicmp(srcPath, "Cdrom0:", 7) != 0);
    qi.itemMode = outMode;
    std::vector<QueueItem> q; q.push_back(qi);
    std::vector<bool> done(1, false);
    ExecuteConversionBatch(q, done, destDrive.c_str(), outMode, cfg);

    LogPrintf("\n%s! Press A or B to exit.\n", done[0] ? "Conversion Complete" : "Conversion Failed");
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
    (void)hdrPath;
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
        scr += "  \x84" "Start: Save Title\x9D   \x8D" "B: Cancel\x9D\n";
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
static std::string ReadStfsUtf16At(const unsigned char *hdr, size_t len, size_t baseOff) {
    std::string name;
    if (len >= baseOff + 128) {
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
    return name;
}

static std::string ReadGodDisplayName(const unsigned char *hdr, size_t len, const char *fallbackId) {
    std::string name = ReadStfsUtf16At(hdr, len, 0x411);
    if (name.empty()) name = ReadStfsUtf16At(hdr, len, 0x1691);
    return name.empty() ? std::string(fallbackId) : name;
}

static bool IsOgXboxStfsTitle(const char *tidHex, const unsigned char *hdr, size_t len) {
    const char *drives[] = { "Hdd1:\\", "Usb0:\\", "Usb1:\\" };
    if (tidHex && *tidHex) {
        for (int d = 0; d < 3; ++d) {
            std::string ogDir = std::string(drives[d]) + "Content\\0000000000000000\\" + tidHex + "\\00005000";
            if (GetFileAttributesA(ogDir.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
            std::string x360Dir = std::string(drives[d]) + "Content\\0000000000000000\\" + tidHex + "\\00007000";
            if (GetFileAttributesA(x360Dir.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
        }
    }
    unsigned int tid = 0;
    if (len >= 0x364) {
        tid = ((unsigned int)hdr[0x360] << 24) | ((unsigned int)hdr[0x361] << 16) | ((unsigned int)hdr[0x362] << 8) | (unsigned int)hdr[0x363];
    }
    if (tid == 0 && tidHex && *tidHex) tid = (unsigned int)strtoul(tidHex, NULL, 16);
    if (tid == 0 || (tid >> 16) == 0xFFFE) return false;
    unsigned int lo = tid & 0xFFFFU;
    return (lo > 0 && lo < 0x07D0U);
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
                if (fdCon.nFileSizeHigh != 0 || (fdCon.nFileSizeLow != 0xB000 && fdCon.nFileSizeLow != 0xA000)) continue;
                std::string hdrPath = subDir + fdCon.cFileName;
                if (GetFileAttributesA((hdrPath + ".data").c_str()) == INVALID_FILE_ATTRIBUTES) continue;
                FILE *f = fopen(hdrPath.c_str(), "rb");
                if (!f) continue;
                std::vector<unsigned char> hdr(0x1800, 0);
                size_t rd = fread(&hdr.front(), 1, 0x1800, f);
                fclose(f);
                if (rd < 0x1712 || (memcmp(&hdr.front(), "LIVE", 4) != 0 && memcmp(&hdr.front(), "CON ", 4) != 0 && memcmp(&hdr.front(), "PIRS", 4) != 0)) continue;
                TitleEntry te;
                std::string discTag;
                if (hdr[0x367] > 1) {
                    char db[32]; _snprintf(db, sizeof(db), " [Disc %u/%u]", (unsigned int)hdr[0x366], (unsigned int)hdr[0x367]);
                    discTag = db;
                }
                std::string bakTag = HasGodHeaderBackup(hdrPath.c_str()) ? " [BAK]" : "";
                te.label = std::string(t == 0 ? "[OG Xbox] " : "[Xbox 360] ") + ReadGodDisplayName(&hdr.front(), rd, fdTid.cFileName) + discTag + bakTag;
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

struct LibEntry { std::string label; std::string path; };

static void SortAndEmitLibEntries(std::vector<LibEntry> &found, std::vector<std::string> &labels, std::vector<std::string> &paths, std::vector<bool> &isDir) {
    for (size_t i = 0; i < found.size(); ++i) {
        for (size_t j = i + 1; j < found.size(); ++j) {
            if (_stricmp(found[j].label.c_str(), found[i].label.c_str()) < 0) { LibEntry tmp = found[i]; found[i] = found[j]; found[j] = tmp; }
        }
    }
    for (size_t i = 0; i < found.size(); ++i) { labels.push_back(found[i].label); paths.push_back(found[i].path); isDir.push_back(false); }
}

static void ScanAllDrivesGodLibrary(std::vector<std::string> &labels, std::vector<std::string> &paths, std::vector<bool> &isDir) {
    const char *drives[] = { "Hdd1:\\", "Usb0:\\", "Usb1:\\" };
    const char *tags[]   = { " [Hdd1]", " [Usb0]", " [Usb1]" };
    std::vector<LibEntry> found;
    for (int d = 0; d < 3; ++d) {
        if (GetFileAttributesA(drives[d]) == INVALID_FILE_ATTRIBUTES) continue;
        std::vector<std::string> dl, dp; std::vector<bool> dd;
        ScanInstalledGodTitles(drives[d], dl, dp, dd);
        for (size_t i = 0; i < dl.size(); ++i) {
            LibEntry e; e.label = dl[i] + tags[d]; e.path = dp[i];
            found.push_back(e);
        }
    }
    SortAndEmitLibEntries(found, labels, paths, isDir);
}

static bool ShouldSkipGameScanDir(const char *name) {
    if (!name || !*name || name[0] == '.') return true;
    const char *skip[] = { "Content", "$SystemUpdate", "Apps", "Homebrew", "Aurora", "Freestyle", "DashLaunch", "XeXMenu", "Compatibility", "Cache", "Media", "mindex" };
    for (int i = 0; i < (int)(sizeof(skip) / sizeof(skip[0])); ++i) {
        if (_stricmp(name, skip[i]) == 0) return true;
    }
    if (_strnicmp(name, "omni_", 5) == 0) return true;
    return false;
}

static void ScanFolderGamesRecursive(const std::string &dir, const char *driveTag, int depth, std::vector<LibEntry> &found) {
    if (depth > 3) return;
    if (depth > 0) {
        bool hasXex = (GetFileAttributesA((dir + "\\default.xex").c_str()) != INVALID_FILE_ATTRIBUTES);
        bool hasXbe = !hasXex && (GetFileAttributesA((dir + "\\default.xbe").c_str()) != INVALID_FILE_ATTRIBUTES);
        if (hasXex || hasXbe) {
            char titleBuf[128] = {0};
            int isOg = hasXbe ? 1 : 0;
            ExtractFolderGameTitle(dir.c_str(), titleBuf, sizeof(titleBuf), &isOg);
            const char *leaf = strrchr(dir.c_str(), '\\');
            std::string disp = titleBuf[0] ? std::string(titleBuf) : (leaf && *(leaf + 1) ? std::string(leaf + 1) : dir);
            LibEntry e;
            e.label = std::string(isOg ? "[OG Folder] " : "[360 Folder] ") + disp + driveTag;
            e.path = dir;
            found.push_back(e);
            return; // Do not recurse inside an already-found game folder
        }
    }
    if (depth == 3) return;
    std::string pat = dir + (dir[dir.size() - 1] == '\\' ? "*" : "\\*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (ShouldSkipGameScanDir(fd.cFileName)) continue;
        std::string child = dir + (dir[dir.size() - 1] == '\\' ? "" : "\\") + fd.cFileName;
        ScanFolderGamesRecursive(child, driveTag, depth + 1, found);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static void ScanAllDrivesFolderGames(std::vector<std::string> &labels, std::vector<std::string> &paths, std::vector<bool> &isDir) {
    g_con.ClearNoRender();
    g_con.Display("\n  Scanning drives for Folder Games (default.xex / default.xbe)...\n  Please wait...\n");
    const char *drives[] = { "Hdd1:\\", "Usb0:\\", "Usb1:\\" };
    const char *tags[]   = { " [Hdd1]", " [Usb0]", " [Usb1]" };
    std::vector<LibEntry> found;
    for (int d = 0; d < 3; ++d) {
        if (GetFileAttributesA(drives[d]) == INVALID_FILE_ATTRIBUTES) continue;
        ScanFolderGamesRecursive(drives[d], tags[d], 0, found);
    }
    SortAndEmitLibEntries(found, labels, paths, isDir);
}

static void ScanAllDrivesDlcLibrary(std::vector<std::string> &labels, std::vector<std::string> &paths, std::vector<bool> &isDir) {
    const char *drives[]   = { "Hdd1:\\", "Usb0:\\", "Usb1:\\" };
    const char *dTags[]    = { " [Hdd1]", " [Usb0]", " [Usb1]" };
    const char *subTypes[] = { "00000002", "000D0000", "000B0000" };
    const char *typeTags[] = { "[DLC]", "[XBLA]", "[TU]" };
    std::vector<LibEntry> found;
    for (int d = 0; d < 3; ++d) {
        if (GetFileAttributesA(drives[d]) == INVALID_FILE_ATTRIBUTES) continue;
        std::string base = std::string(drives[d]) + "Content\\0000000000000000\\";
        WIN32_FIND_DATAA fdTid;
        HANDLE hTid = FindFirstFileA((base + "*").c_str(), &fdTid);
        if (hTid == INVALID_HANDLE_VALUE) continue;
        do {
            if (!(fdTid.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fdTid.cFileName[0] == '.') continue;
            for (int t = 0; t < 3; ++t) {
                std::string subDir = base + fdTid.cFileName + "\\" + subTypes[t] + "\\";
                WIN32_FIND_DATAA fdCon;
                HANDLE hCon = FindFirstFileA((subDir + "*").c_str(), &fdCon);
                if (hCon == INVALID_HANDLE_VALUE) continue;
                do {
                    if (fdCon.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    std::string pkgPath = subDir + fdCon.cFileName;
                    FILE *f = fopen(pkgPath.c_str(), "rb");
                    if (!f) continue;
                    std::vector<unsigned char> hdr(0x1800, 0);
                    size_t rd = fread(&hdr.front(), 1, 0x1800, f);
                    fclose(f);
                    if (rd < 0x1712 || (memcmp(&hdr.front(), "LIVE", 4) != 0 && memcmp(&hdr.front(), "CON ", 4) != 0 && memcmp(&hdr.front(), "PIRS", 4) != 0)) continue;
                    bool isOg = IsOgXboxStfsTitle(fdTid.cFileName, &hdr.front(), rd);
                    std::string gameName = ReadStfsUtf16At(&hdr.front(), rd, 0x1691);
                    std::string itemName = ReadStfsUtf16At(&hdr.front(), rd, 0x411);
                    if (gameName.empty()) gameName = itemName.empty() ? std::string(fdTid.cFileName) : itemName;
                    LibEntry e;
                    std::string sysTag = isOg ? "[OG Xbox] " : "[Xbox 360] ";
                    bool itemStartsWithGame = !itemName.empty() && itemName.size() >= gameName.size() && _strnicmp(itemName.c_str(), gameName.c_str(), gameName.size()) == 0;
                    if (!itemName.empty() && _stricmp(itemName.c_str(), gameName.c_str()) != 0) {
                        if (itemStartsWithGame) e.label = sysTag + itemName + " " + typeTags[t] + dTags[d];
                        else e.label = sysTag + gameName + " - " + typeTags[t] + " " + itemName + dTags[d];
                    } else {
                        e.label = sysTag + gameName + " " + typeTags[t] + dTags[d];
                    }
                    e.path = pkgPath;
                    found.push_back(e);
                } while (FindNextFileA(hCon, &fdCon));
                FindClose(hCon);
            }
        } while (FindNextFileA(hTid, &fdTid));
        FindClose(hTid);
    }
    SortAndEmitLibEntries(found, labels, paths, isDir);
}

static void ScanAllDrivesSavesLibrary(std::vector<std::string> &labels, std::vector<std::string> &paths, std::vector<bool> &isDir) {
    const char *drives[] = { "Hdd1:\\", "Usb0:\\", "Usb1:\\" };
    const char *dTags[]  = { " [Hdd1]", " [Usb0]", " [Usb1]" };
    std::vector<LibEntry> found;
    for (int d = 0; d < 3; ++d) {
        if (GetFileAttributesA(drives[d]) == INVALID_FILE_ATTRIBUTES) continue;
        std::string contentRoot = std::string(drives[d]) + "Content\\";
        WIN32_FIND_DATAA fdProf;
        HANDLE hProf = FindFirstFileA((contentRoot + "E000*").c_str(), &fdProf);
        if (hProf == INVALID_HANDLE_VALUE) continue;
        do {
            if (!(fdProf.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            std::string profBase = contentRoot + fdProf.cFileName + "\\";
            std::string profShort = fdProf.cFileName;
            if (profShort.size() > 8) profShort = profShort.substr(profShort.size() - 6);
            WIN32_FIND_DATAA fdTid;
            HANDLE hTid = FindFirstFileA((profBase + "*").c_str(), &fdTid);
            if (hTid == INVALID_HANDLE_VALUE) continue;
            do {
                if (!(fdTid.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fdTid.cFileName[0] == '.') continue;
                std::string saveDir = profBase + fdTid.cFileName + "\\00000001\\";
                WIN32_FIND_DATAA fdSave;
                HANDLE hSave = FindFirstFileA((saveDir + "*").c_str(), &fdSave);
                if (hSave == INVALID_HANDLE_VALUE) continue;
                do {
                    if (fdSave.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    std::string savePath = saveDir + fdSave.cFileName;
                    FILE *f = fopen(savePath.c_str(), "rb");
                    if (!f) continue;
                    std::vector<unsigned char> hdr(0x1800, 0);
                    size_t rd = fread(&hdr.front(), 1, 0x1800, f);
                    fclose(f);
                    if (rd < 0x1712 || (memcmp(&hdr.front(), "LIVE", 4) != 0 && memcmp(&hdr.front(), "CON ", 4) != 0 && memcmp(&hdr.front(), "PIRS", 4) != 0)) continue;
                    bool isOg = IsOgXboxStfsTitle(fdTid.cFileName, &hdr.front(), rd);
                    std::string gameName = ReadStfsUtf16At(&hdr.front(), rd, 0x1691);
                    std::string saveName = ReadStfsUtf16At(&hdr.front(), rd, 0x411);
                    if (gameName.empty()) gameName = saveName.empty() ? std::string(fdTid.cFileName) : saveName;
                    LibEntry e;
                    std::string sysTag = isOg ? "[OG Xbox] " : "[Xbox 360] ";
                    bool saveStartsWithGame = !saveName.empty() && saveName.size() >= gameName.size() && _strnicmp(saveName.c_str(), gameName.c_str(), gameName.size()) == 0;
                    if (!saveName.empty() && _stricmp(saveName.c_str(), gameName.c_str()) != 0) {
                        if (saveStartsWithGame) e.label = sysTag + saveName + " (" + profShort + ")" + dTags[d];
                        else e.label = sysTag + gameName + " - " + saveName + " (" + profShort + ")" + dTags[d];
                    } else {
                        e.label = sysTag + gameName + " (" + profShort + ")" + dTags[d];
                    }
                    e.path = savePath;
                    found.push_back(e);
                } while (FindNextFileA(hSave, &fdSave));
                FindClose(hSave);
            } while (FindNextFileA(hTid, &fdTid));
            FindClose(hTid);
        } while (FindNextFileA(hProf, &fdProf));
        FindClose(hProf);
    }
    SortAndEmitLibEntries(found, labels, paths, isDir);
}

static void WaitAnyKeyOrBack() {
    WaitButtonRelease();
    for (;;) {
        XINPUT_STATE st;
        if (XInputGetState(0, &st) == ERROR_SUCCESS && (st.Gamepad.wButtons & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B))) {
            WaitButtonRelease();
            return;
        }
        Sleep(40);
    }
}

static bool PickIconCandidateInteractive(const std::string &hdrPath, std::vector<unsigned char> &outPng) {
    outPng.clear();
    GodIconChoice *choices = new GodIconChoice[12];
    memset(choices, 0, sizeof(GodIconChoice) * 12);
    LogPrintf("\n  Searching for icons... (This may take a minute)\n");
    int nChoices = CollectGodIconCandidatesEx(hdrPath.c_str(), choices, 12, 1);
    LogPrintf("  Icon candidates found: %d\n", nChoices);
    if (nChoices <= 0) {
        delete[] choices;
        g_con.ClearNoRender();
        g_con.Display("\n  No valid icon candidates found.\n\n  Press A or B to return.\n");
        WaitAnyKeyOrBack();
        return false;
    }
    int pickIdx = 0, loadedPickIdx = -1;
    bool needRedraw = true, accepted = false;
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
                char cInfo[160]; _snprintf(cInfo, sizeof(cInfo), "%s (%u bytes)", choices[ic].label, choices[ic].pngLen); pscr += cInfo;
                if (ic == pickIdx) pscr += "\x9D";
                pscr += "\n";
            }
            pscr += "\n  DPad Up/Down: Choose   A: Apply Icon   B: Cancel / Back\n";
            g_con.ClearNoRender();
            g_con.Display(pscr.c_str());
            if (!activePng.empty()) DrawCombinedIconPreview(&activePng[0], (unsigned int)activePng.size());
            needRedraw = false;
        }
        XINPUT_STATE ist;
        if (XInputGetState(0, &ist) == ERROR_SUCCESS) {
            if (ist.Gamepad.wButtons & XINPUT_GAMEPAD_DPAD_UP) { pickIdx = (pickIdx + nChoices - 1) % nChoices; WaitButtonRelease(); }
            else if (ist.Gamepad.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) { pickIdx = (pickIdx + 1) % nChoices; WaitButtonRelease(); }
            else if (ist.Gamepad.wButtons & XINPUT_GAMEPAD_A) {
                if (!activePng.empty()) { outPng = activePng; accepted = true; }
                WaitButtonRelease(); break;
            }
            else if (ist.Gamepad.wButtons & XINPUT_GAMEPAD_B) { WaitButtonRelease(); break; }
        }
        Sleep(40);
    }
    delete[] choices;
    CleanupStagedIconTempFiles();
    return accepted;
}

static bool RunGodPatchToolSubmenu(const std::string &hdrPath, const std::string &dispLabel, QueueItem &outQueueItem, bool &dirDirty) {
    const int kOptCount = 11;
    const char *opts[kOptCount] = {
        "Quick Auto-Fix All (Queue: Title + Icon + Disc # + SHA-1)",
        "Edit / Fix Title Name Only (Immediate)",
        "Change / Fix NXE Icon Only (Immediate)",
        "Clear Embedded Icon From Header (Immediate)",
        "Verify & Fix Disc Number (Auto / Manual)",
        "Verify & Fix TitleID / MediaID / Content Type",
        "Verify & Repair Header SHA-1 & SVOD Info",
        "Unlock GOD License Header (LIVE + 0xFF)",
        "Inspect Full Header & Disc Info (Read-Only)",
        "Verify Full GOD Data Integrity (All Data00xx Hash Tables)",
        "Backup / Restore / Delete 44KB Header (game:\\header_backups\\)"
    };
    int sel = 0;
    WaitButtonRelease();
    for (;;) {
        bool hasBak = (HasGodHeaderBackup(hdrPath.c_str()) != 0);
        std::string scr = "\n  ==========================================================\n";
        scr += "  ALL-IN-ONE GOD PATCHER\n";
        scr += "  Title: " + dispLabel + (hasBak ? "  [BACKUP EXISTS]\n" : "  [No Backup]\n");
        scr += "  ==========================================================\n\n";
        for (int i = 0; i < kOptCount; ++i) {
            scr += (i == sel) ? "  \x8F> " : "    ";
            scr += opts[i];
            if (i == sel) scr += "\x9D";
            scr += "\n";
        }
        scr += "\n  DPad Up/Down: Select   A: Run Tool   B: Back\n";
        g_con.ClearNoRender();
        g_con.Display(scr.c_str());

        XINPUT_STATE st;
        if (XInputGetState(0, &st) == ERROR_SUCCESS) {
            if (st.Gamepad.wButtons & XINPUT_GAMEPAD_DPAD_UP) { sel = (sel + kOptCount - 1) % kOptCount; WaitButtonRelease(); }
            else if (st.Gamepad.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) { sel = (sel + 1) % kOptCount; WaitButtonRelease(); }
            else if (st.Gamepad.wButtons & XINPUT_GAMEPAD_B) { WaitButtonRelease(); return false; }
            else if (st.Gamepad.wButtons & XINPUT_GAMEPAD_A) {
                WaitButtonRelease();
                if (sel == 0) {
                    std::string chosenCustom;
                    std::string baseTitle = ExtractGameNameForPatch(hdrPath, dispLabel);
                    if (!PromptPatchTitleModeAndEdit(hdrPath, baseTitle, chosenCustom)) continue;
                    outQueueItem.customTitle = chosenCustom;
                    if (!chosenCustom.empty()) outQueueItem.displayName = chosenCustom;
                    std::vector<unsigned char> pickedPng;
                    if (!PickIconCandidateInteractive(hdrPath, pickedPng)) continue;
                    outQueueItem.customPng = pickedPng;
                    return true; // Queue for batch
                } else if (sel == 1) {
                    std::string chosenCustom;
                    std::string baseTitle = ExtractGameNameForPatch(hdrPath, dispLabel);
                    if (PromptPatchTitleModeAndEdit(hdrPath, baseTitle, chosenCustom) && !chosenCustom.empty()) {
                        bool applySibs = PromptYesNo("Multi-Disc Title Sync", "Also apply this title to all sibling discs in this TitleID folder?");
                        ClearScreen();
                        int rc = PatchGodTitleOnly(hdrPath.c_str(), chosenCustom.c_str(), applySibs ? 1 : 0, LogPrintf);
                        LogPrintf(rc == 0 ? "\n  Done! Press A or B to continue.\n" : "\n  Failed to update title. Press A or B.\n");
                        dirDirty = true;
                        WaitAnyKeyOrBack();
                    }
                } else if (sel == 2) {
                    std::vector<unsigned char> pickedPng;
                    if (PickIconCandidateInteractive(hdrPath, pickedPng)) {
                        ClearScreen();
                        int rc = PatchGodIconOnly(hdrPath.c_str(), &pickedPng[0], (unsigned int)pickedPng.size(), LogPrintf);
                        LogPrintf(rc == 0 ? "\n  Done! Press A or B to continue.\n" : "\n  Failed to write icon. Press A or B.\n");
                        WaitAnyKeyOrBack();
                    }
                } else if (sel == 3) {
                    if (PromptYesNo("Clear Embedded Icon", "Zero out embedded icon slots (0x1712..0xB000) and rehash?")) {
                        ClearScreen();
                        int rc = ClearGodStorageIcon(hdrPath.c_str(), LogPrintf);
                        LogPrintf(rc == 0 ? "\n  Done! Press A or B to continue.\n" : "\n  Failed to clear icon. Press A or B.\n");
                        WaitAnyKeyOrBack();
                    }
                } else if (sel == 4) {
                    GodHeaderAuditInfo info;
                    if (InspectGodHeader(hdrPath.c_str(), &info) == 0) {
                        int dSel = 0, manD = info.discNum > 0 ? (int)info.discNum : 1, manT = info.totalDiscs >= (unsigned int)manD ? (int)info.totalDiscs : manD;
                        for (;;) {
                            char dBuf[512];
                            _snprintf(dBuf, sizeof(dBuf),
                                "\n  ==========================================================\n"
                                "  VERIFY & FIX DISC NUMBER (0x366 / 0x367)\n"
                                "  ==========================================================\n\n"
                                "  Header Disc Info : Disc %u of %u\n"
                                "  Exec (%s) Info   : %s (Disc %u of %u)\n\n"
                                "  %s Auto-Fix from Executable%s\n"
                                "  %s Manual Override: Disc %d of %d (Left/Right: Disc, LB/RB: Total)%s\n\n"
                                "  A: Apply   B: Back\n",
                                info.discNum, info.totalDiscs,
                                info.execFound ? info.execName : "none",
                                info.execFound ? "Found" : "Not Found", info.execDiscNum, info.execTotalDiscs,
                                (dSel == 0) ? "\x8F>" : " ", (dSel == 0) ? "\x9D" : "",
                                (dSel == 1) ? "\x8F>" : " ", manD, manT, (dSel == 1) ? "\x9D" : "");
                            g_con.ClearNoRender(); g_con.Display(dBuf);
                            XINPUT_STATE dst;
                            if (XInputGetState(0, &dst) == ERROR_SUCCESS) {
                                if (dst.Gamepad.wButtons & (XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN)) { dSel ^= 1; WaitButtonRelease(); }
                                else if (dSel == 1 && (dst.Gamepad.wButtons & XINPUT_GAMEPAD_DPAD_LEFT)) { if (manD > 1) manD--; WaitButtonRelease(); }
                                else if (dSel == 1 && (dst.Gamepad.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT)) { if (manD < 9) { manD++; if (manT < manD) manT = manD; } WaitButtonRelease(); }
                                else if (dSel == 1 && (dst.Gamepad.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER)) { if (manT > manD) manT--; WaitButtonRelease(); }
                                else if (dSel == 1 && (dst.Gamepad.wButtons & XINPUT_GAMEPAD_RIGHT_SHOULDER)) { if (manT < 9) manT++; WaitButtonRelease(); }
                                else if (dst.Gamepad.wButtons & XINPUT_GAMEPAD_A) {
                                    WaitButtonRelease();
                                    ClearScreen();
                                    int rc = (dSel == 0) ? PatchGodDiscInfo(hdrPath.c_str(), 0, 0, LogPrintf) : PatchGodDiscInfo(hdrPath.c_str(), manD, manT, LogPrintf);
                                    LogPrintf(rc == 0 ? "\n  Done! Press A or B to continue.\n" : "\n  Failed to update disc info. Press A or B.\n");
                                    dirDirty = true;
                                    WaitAnyKeyOrBack();
                                    break;
                                } else if (dst.Gamepad.wButtons & XINPUT_GAMEPAD_B) { WaitButtonRelease(); break; }
                            }
                            Sleep(40);
                        }
                    } else {
                        ClearScreen();
                        LogPrintf("\x8D" "Error: Unable to inspect GOD header.\x9D" "\nPress A or B to return.\n");
                        WaitAnyKeyOrBack();
                    }
                } else if (sel == 5) {
                    if (PromptYesNo("Sync TitleID / MediaID / Type", "Sync 0x344/0x354/0x360 from default.xex/default.xbe and rehash?")) {
                        ClearScreen();
                        int rc = PatchGodIdsAndType(hdrPath.c_str(), LogPrintf);
                        LogPrintf(rc == 0 ? "\n  Done! Press A or B to continue.\n" : "\n  Failed to sync IDs. Press A or B.\n");
                        dirDirty = true;
                        WaitAnyKeyOrBack();
                    }
                } else if (sel == 6) {
                    if (PromptYesNo("Repair Header SHA-1 & SVOD", "Verify Data0000 MHT topHash, part count, total size, and rehash 0x32C?")) {
                        ClearScreen();
                        int rc = RepairGodSha1AndSvodHeader(hdrPath.c_str(), LogPrintf);
                        LogPrintf(rc == 0 ? "\n  Done! Press A or B to continue.\n" : "\n  Repair failed. Press A or B.\n");
                        WaitAnyKeyOrBack();
                    }
                } else if (sel == 7) {
                    if (PromptYesNo("Unlock GOD License Header", "Set LIVE magic + 0xFF license mask (0x22C..0x247) and rehash?")) {
                        ClearScreen();
                        int rc = UnlockGodLicenseHeader(hdrPath.c_str(), LogPrintf);
                        LogPrintf(rc == 0 ? "\n  Done! Press A or B to continue.\n" : "\n  Unlock failed. Press A or B.\n");
                        WaitAnyKeyOrBack();
                    }
                } else if (sel == 8) {
                    GodHeaderAuditInfo info;
                    if (InspectGodHeader(hdrPath.c_str(), &info) == 0) {
                        char iBuf[1024];
                        _snprintf(iBuf, sizeof(iBuf),
                            "\n  ==========================================================\n"
                            "  GOD HEADER DIAGNOSTIC AUDIT (READ-ONLY)\n"
                            "  ==========================================================\n\n"
                            "  Magic / Unlocked : %s  | License: %s\n"
                            "  Header SHA-1     : %s  | TopHash: %s\n"
                            "  Header TID / MID : %08X / %08X (Type %08X)\n"
                            "  Exec   TID / MID : %08X / %08X (%s)\n"
                            "  Disc Number      : Header %u/%u | Exec %u/%u\n"
                            "  Display Name     : %s\n"
                            "  Title Name       : %s\n"
                            "  Icon Sizes       : Slot1=%u bytes | Slot2=%u bytes\n"
                            "  Data Parts       : Header=%u | Found=%u\n"
                            "  Header Backup    : %s (game:\\header_backups\\)\n\n"
                            "  Press A or B to return.\n",
                            info.magic, info.licenseUnlocked ? "UNLOCKED" : "LOCKED",
                            info.sha1Valid ? "VALID" : "INVALID", info.topHashValid ? "VALID" : "MISMATCH",
                            info.titleId, info.mediaId, info.contentType,
                            info.execTitleId, info.execMediaId, info.execFound ? info.execName : "Not Found",
                            info.discNum, info.totalDiscs, info.execDiscNum, info.execTotalDiscs,
                            info.displayName, info.titleName,
                            info.icon1Size, info.icon2Size,
                            info.partCountHeader, info.partCountFound,
                            info.hasBackup ? "EXISTS" : "None");
                        g_con.ClearNoRender(); g_con.Display(iBuf);
                        WaitAnyKeyOrBack();
                    } else {
                        ClearScreen();
                        LogPrintf("\x8D" "Error: Unable to inspect GOD header.\x9D" "\nPress A or B to return.\n");
                        WaitAnyKeyOrBack();
                    }
                } else if (sel == 9) {
                    ClearScreen();
                    LogPrintf("Verifying full GOD data integrity for %s...\n\n", dispLabel.c_str());
                    VerifyGodFullIntegrity(hdrPath.c_str(), LogPrintf);
                    LogPrintf("\n  Press A or B to return.\n");
                    WaitAnyKeyOrBack();
                } else if (sel == 10) {
                    int bSel = 0;
                    for (;;) {
                        bool bakNow = (HasGodHeaderBackup(hdrPath.c_str()) != 0);
                        std::string bscr = "\n  ==========================================================\n";
                        bscr += "  HEADER BACKUP / RESTORE / DELETE (game:\\header_backups\\)\n";
                        bscr += bakNow ? "  Backup Status: [BACKUP EXISTS]\n" : "  Backup Status: None\n";
                        bscr += "  Safe from Aurora / NXE duplicate game scanning!\n";
                        bscr += "  ==========================================================\n\n";
                        bscr += (bSel == 0) ? "  \x8F> Backup Current 44KB Header\x9D\n" : "    Backup Current 44KB Header\n";
                        bscr += (bSel == 1) ? "  \x8F> Restore 44KB Header From Backup\x9D\n" : "    Restore 44KB Header From Backup\n";
                        bscr += (bSel == 2) ? "  \x8F> Delete Saved Header Backup\x9D\n" : "    Delete Saved Header Backup\n";
                        bscr += "\n  DPad Up/Down: Choose   A: Run   B: Back\n";
                        g_con.ClearNoRender(); g_con.Display(bscr.c_str());
                        XINPUT_STATE bst;
                        if (XInputGetState(0, &bst) == ERROR_SUCCESS) {
                            if (bst.Gamepad.wButtons & XINPUT_GAMEPAD_DPAD_UP) { bSel = (bSel + 2) % 3; WaitButtonRelease(); }
                            else if (bst.Gamepad.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) { bSel = (bSel + 1) % 3; WaitButtonRelease(); }
                            else if (bst.Gamepad.wButtons & XINPUT_GAMEPAD_A) {
                                WaitButtonRelease();
                                if (bSel == 0) {
                                    ClearScreen();
                                    char bp[320] = {0};
                                    int rc = BackupGodHeaderToAppDir(hdrPath.c_str(), bp, sizeof(bp), LogPrintf);
                                    LogPrintf(rc == 0 ? "\n  Backup saved! Press A or B.\n" : "\n  Backup failed. Press A or B.\n");
                                    dirDirty = true;
                                    WaitAnyKeyOrBack();
                                    break;
                                } else if (bSel == 1) {
                                    ClearScreen();
                                    int rc = RestoreGodHeaderFromAppDir(hdrPath.c_str(), LogPrintf);
                                    LogPrintf(rc == 0 ? "\n  Header restored! Press A or B.\n" : "\n  Restore failed. Press A or B.\n");
                                    dirDirty = true;
                                    WaitAnyKeyOrBack();
                                    break;
                                } else if (bSel == 2) {
                                    if (PromptYesNo("Delete Header Backup", "Permanently delete the saved 44KB header backup?")) {
                                        ClearScreen();
                                        int rc = DeleteGodHeaderBackup(hdrPath.c_str(), LogPrintf);
                                        LogPrintf(rc == 0 ? "\n  Backup deleted! Press A or B.\n" : "\n  Delete failed (no backup?). Press A or B.\n");
                                        dirDirty = true;
                                        WaitAnyKeyOrBack();
                                        break;
                                    }
                                }
                            } else if (bst.Gamepad.wButtons & XINPUT_GAMEPAD_B) { WaitButtonRelease(); break; }
                        }
                        Sleep(40);
                    }
                }
            }
        }
        Sleep(40);
    }
}

static void RunBatchGodPatchMenu(const std::vector<std::string> &paths, const std::vector<std::string> &labels, bool &dirDirty) {
    if (paths.empty()) return;
    const char *opts[4] = {
        "Batch Backup ALL 44KB Headers (game:\\header_backups\\)",
        "Batch Unlock ALL GOD License Headers (LIVE + 0xFF)",
        "Batch Verify & Repair ALL Header SHA-1 & SVOD Info",
        "Batch Verify Full GOD Data Integrity (All Titles)"
    };
    int sel = 0;
    WaitButtonRelease();
    for (;;) {
        char hdr[256];
        _snprintf(hdr, sizeof(hdr),
            "\n  ==========================================================\n"
            "  BATCH GOD PATCHER (%u Installed Titles)\n"
            "  ==========================================================\n\n",
            (unsigned int)paths.size());
        std::string scr = hdr;
        for (int i = 0; i < 4; ++i) {
            scr += (i == sel) ? "  \x8F> " : "    ";
            scr += opts[i];
            if (i == sel) scr += "\x9D";
            scr += "\n";
        }
        scr += "\n  DPad Up/Down: Select   A: Run Batch   B: Back\n";
        g_con.ClearNoRender(); g_con.Display(scr.c_str());
        XINPUT_STATE st;
        if (XInputGetState(0, &st) == ERROR_SUCCESS) {
            if (st.Gamepad.wButtons & XINPUT_GAMEPAD_DPAD_UP) { sel = (sel + 3) % 4; WaitButtonRelease(); }
            else if (st.Gamepad.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) { sel = (sel + 1) % 4; WaitButtonRelease(); }
            else if (st.Gamepad.wButtons & XINPUT_GAMEPAD_B) { WaitButtonRelease(); return; }
            else if (st.Gamepad.wButtons & XINPUT_GAMEPAD_A) {
                WaitButtonRelease();
                if (!PromptYesNo("Confirm Batch Operation", opts[sel])) continue;
                ClearScreen();
                int okCnt = 0, failCnt = 0;
                for (size_t i = 0; i < paths.size(); ++i) {
                    LogPrintf("[%u/%u] %s\n", (unsigned int)(i + 1), (unsigned int)paths.size(), labels[i].c_str());
                    int rc = 1;
                    if (sel == 0) { char bp[320] = {0}; rc = BackupGodHeaderToAppDir(paths[i].c_str(), bp, sizeof(bp), LogPrintf); }
                    else if (sel == 1) rc = UnlockGodLicenseHeader(paths[i].c_str(), LogPrintf);
                    else if (sel == 2) rc = RepairGodSha1AndSvodHeader(paths[i].c_str(), LogPrintf);
                    else if (sel == 3) rc = VerifyGodFullIntegrity(paths[i].c_str(), LogPrintf);
                    if (rc == 0) okCnt++; else failCnt++;
                }
                LogPrintf("\n  === Batch Complete: %d OK, %d Failed ===\n  Press A or B to return.\n", okCnt, failCnt);
                dirDirty = true;
                WaitAnyKeyOrBack();
                return;
            }
        }
        Sleep(40);
    }
}

static int g_saverStyle = 0; // 0=Confetti->Matrix, 1=Confetti, 2=Matrix, 3=Starfield
static int g_saverColor = 0; // 0=Rainbow, 1=Green, 2=Cyan, 3=Gold, 4=Red, 5=White
static void LoadSaverSettings() { FILE *f = fopen("game:\\screensaver.ini", "r"); if (f) { fscanf(f, "%d %d", &g_saverStyle, &g_saverColor); fclose(f); } }
static void SaveSaverSettings() { FILE *f = fopen("game:\\screensaver.ini", "w"); if (f) { fprintf(f, "%d %d\n", g_saverStyle, g_saverColor); fclose(f); } }
static char GetSaverCol(int t, int idx, DWORD s) {
    const char *rb = "\x8D\x82\x90\x81\x83\x8F\x84\x85"; // Red, Orange, Gold, Green, Cyan, Blue, Purple, Pink
    if (t == 1) return idx == 0 ? '\x9D' : '\x81'; // Matrix Green
    if (t == 2) return idx == 0 ? '\x9D' : '\x83'; // Cyber Cyan
    if (t == 3) return idx == 0 ? '\x9D' : '\x90'; // Solar Gold
    if (t == 4) return idx == 0 ? '\x9D' : '\x8D'; // Crimson Red
    if (t == 5) return '\x9D';                     // Pure White
    if (t == 6) return idx == 0 ? '\x9D' : '\x82'; // Blaze Orange
    if (t == 7) return idx == 0 ? '\x9D' : '\x8F'; // Electric Blue
    if (t == 8) return idx == 0 ? '\x9D' : '\x84'; // Royal Purple
    if (t == 9) return idx == 0 ? '\x9D' : '\x85'; // Neon Pink
    return rb[(idx + (int)(s & 7)) % 8];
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
static void ShowRainbowCelebration(const char *headline, const char *detail, bool forceMinConfetti = true, bool showMessage = true) {
    WaitButtonRelease();
    UINT fw = 88, fh = 28;
    g_con.GetFullScreenGridSize(&fw, &fh);
    const int W = (fw >= 40 && fw <= 160) ? (int)fw : 88;
    const int H = (fh >= 16 && fh <= 64) ? (int)fh : 28;
    DWORD startTick = GetTickCount(), seed = GetTickCount();
    const char *cGlyphs = "*+o.#~*", *mGlyphs = "0123456789ABCDEFXYZ#$%@*+=:<>";
    int numMG = (int)strlen(mGlyphs), burst = 0;
    struct Pt { int x, y, vx, vy, c, g, l; }; std::vector<Pt> pts(96);
    for (size_t i = 0; i < pts.size(); ++i) { seed = seed * 1664525U + 1013904223U; pts[i].x = (int)((seed >> 8) % W); pts[i].y = (int)((seed >> 16) % H); pts[i].vx = (i % 5 == 0) ? 1 : (i % 5 == 1 ? -1 : 0); pts[i].vy = 1; pts[i].c = (int)(i % 5); pts[i].g = (int)(i % 7); pts[i].l = 12; }
    std::vector<int> hy(W, 0), tl(W, 5), sp(W, 1), tk(W, 0);
    for (int c = 0; c < W; ++c) { seed = seed * 1664525U + 1013904223U; hy[c] = (int)((seed >> 8) % H); tl[c] = 4 + (int)((seed >> 16) % 9); sp[c] = 1 + (int)((seed >> 24) % 2); }
    int boxW = 52;
    int boxL = (W > boxW) ? ((W - boxW) / 2) : 0;
    int boxTop = (H > 9) ? ((H - 7) / 2) : 2;
    XINPUT_STATE st;
    for (;;) {
        ZeroMemory(&st, sizeof(st));
        if (XInputGetState(0, &st) == ERROR_SUCCESS) {
            bool anyStick = (abs(st.Gamepad.sThumbLX) > 16000 || abs(st.Gamepad.sThumbLY) > 16000);
            if (!showMessage) {
                if (st.Gamepad.wButtons != 0 || anyStick) { WaitButtonRelease(); return; }
            } else {
                if (st.Gamepad.wButtons & XINPUT_GAMEPAD_A) { WaitButtonRelease(); return; }
                if (st.Gamepad.wButtons != 0 || anyStick) { startTick = GetTickCount(); }
            }
        }
        if (showMessage && forceMinConfetti && ((GetTickCount() - startTick) >= 60000U)) {
            ShowRainbowCelebration(NULL, NULL, false, false);
            WaitButtonRelease();
            Sleep(120);
            startTick = GetTickCount();
            continue;
        }
        int stNow = (showMessage && forceMinConfetti) ? 0 : g_saverStyle;
        int colNow = (showMessage && forceMinConfetti) ? 0 : g_saverColor;
        std::vector<std::string> grid(H, std::string(W, ' ')), cg(H, std::string(W, '\x9D'));
        if (stNow == 0) {
            if (++burst % 10 == 0) { seed = seed * 1664525U + 1013904223U; int bx = 4 + (int)((seed >> 8) % (W - 8)), by = 2 + (int)((seed >> 16) % (H - 4)); int dx[] = { -2,0,2,-2,2,-1,0,1 }, dy[] = { -1,-1,-1,0,0,1,1,1 }; for (int k = 0; k < 8; ++k) { size_t idx = (size_t)((burst + k) % pts.size()); pts[idx].x = bx; pts[idx].y = by; pts[idx].vx = dx[k]; pts[idx].vy = dy[k]; pts[idx].c = (burst + k) % 5; pts[idx].g = k % 7; pts[idx].l = 10; } }
            for (size_t i = 0; i < pts.size(); ++i) { if (pts[i].y >= 0 && pts[i].y < H && pts[i].x >= 0 && pts[i].x < W) { grid[pts[i].y][pts[i].x] = cGlyphs[pts[i].g]; cg[pts[i].y][pts[i].x] = GetSaverCol(colNow, pts[i].c, (DWORD)i); } pts[i].x = (pts[i].x + pts[i].vx + W) % W; pts[i].y += pts[i].vy; if (--pts[i].l <= 0 || pts[i].y >= H || pts[i].y < 0) { seed = seed * 1664525U + 1013904223U; pts[i].x = (int)((seed >> 8) % W); pts[i].y = 0; pts[i].vx = (i % 3 == 0) ? 1 : (i % 3 == 1 ? -1 : 0); pts[i].vy = 1; pts[i].c = (pts[i].c + 1) % 5; pts[i].l = H + 2; } }
        } else if (stNow == 1) {
            for (int c = 0; c < W; ++c) { for (int r = 0; r < H; ++r) { int d = hy[c] - r; if (d < 0) d += H; if (d == 0) { seed = seed * 1664525U + 1013904223U; grid[r][c] = mGlyphs[(seed >> 12) % numMG]; cg[r][c] = GetSaverCol(colNow, 0, c); } else if (d < tl[c]) { grid[r][c] = mGlyphs[(c * 7 + r * 13 + hy[c]) % numMG]; cg[r][c] = GetSaverCol(colNow, 1, c + r); } } if (++tk[c] >= sp[c]) { tk[c] = 0; hy[c] = (hy[c] + 1) % H; } }
        } else {
            for (size_t i = 0; i < pts.size(); ++i) { int cx = W / 2, cy = H / 2, dx = pts[i].x - cx, dy = pts[i].y - cy; if (!dx && !dy) dx = 1; pts[i].x += (dx > 0 ? 1 : (dx < 0 ? -1 : 0)) * (abs(dx) > 18 ? 2 : 1); pts[i].y += (dy > 0 ? 1 : (dy < 0 ? -1 : 0)); if (pts[i].x < 0 || pts[i].x >= W || pts[i].y < 0 || pts[i].y >= H) { seed = seed * 1664525U + 1013904223U; pts[i].x = cx - 6 + (int)((seed >> 8) % 13); pts[i].y = cy - 3 + (int)((seed >> 16) % 7); } grid[pts[i].y][pts[i].x] = abs(pts[i].x - cx) > 22 ? '*' : '.'; cg[pts[i].y][pts[i].x] = GetSaverCol(colNow, (int)(i % 5), (DWORD)i); }
        }
        std::vector<std::string> rendered(H);
        std::vector<const char *> linePtrs(H);
        for (int r = 0; r < H; ++r) {
            if (showMessage && headline && r >= boxTop && r <= boxTop + 6) {
                if (r == boxTop || r == boxTop + 6) { rendered[r] = "\x01\x90==================================================\x9D"; }
                else if (r == boxTop + 1) { char b[96]; _snprintf(b, sizeof(b), "\x01\x81%s\x9D", headline); rendered[r] = b; }
                else if (r == boxTop + 3) { char b[96]; _snprintf(b, sizeof(b), "\x01\x9D%s\x9D", detail ? detail : ""); rendered[r] = b; }
                else if (r == boxTop + 5) { rendered[r] = "\x01\x81Press A to continue...\x9D"; }
                else { rendered[r] = ""; }
                linePtrs[r] = rendered[r].c_str();
                continue;
            }
            std::string line; line.reserve(W + 32);
            char lc = '\x9D';
            for (int c = 0; c < W; ++c) { if (grid[r][c] != ' ' && cg[r][c] != lc) { line += cg[r][c]; lc = cg[r][c]; } line += grid[r][c]; }
            if (lc != '\x9D') line += "\x9D";
            rendered[r] = line;
            linePtrs[r] = rendered[r].c_str();
        }
        g_con.DisplayFullScreenLines(&linePtrs.front(), (UINT)H, (UINT)W);
        Sleep(95);
    }
}

static void ShowScreensaverSettingsMenu() {
    const char *sNames[] = { "Confetti", "Matrix Digital Rain", "Starfield Warp" };
    const char *cNames[] = {
        "\x8D" "R\x82" "a\x90" "i\x81" "n\x83" "b\x8F" "o\x84" "w \x85" "(8-Color)\x9D",
        "\x81" "Matrix Green\x9D",
        "\x83" "Cyber Cyan\x9D",
        "\x90" "Solar Gold\x9D",
        "\x8D" "Crimson Red\x9D",
        "\x9D" "Pure White\x9D",
        "\x82" "Blaze Orange\x9D",
        "\x8F" "Electric Blue\x9D",
        "\x84" "Royal Purple\x9D",
        "\x85" "Neon Pink\x9D"
    };
    int origStyle = g_saverStyle, origColor = g_saverColor;
    WaitButtonRelease(); WORD prev = 0; XINPUT_STATE st;
    for (;;) {
        char buf[512]; _snprintf(buf, sizeof(buf), "OmniConvert360 - Screensaver Settings\n=====================================\n(Activates after 1 min idle on menus & success screen)\n\n  \x90" "Style [LB/RB]:\x9D  %s\n  \x90" "Color [Y]:\x9D      %s\n\n  \x8F" "[X]\x9D Preview Selected Screensaver\n  \x81" "[A]\x9D Save & Return\n  \x8D" "[B]\x9D Back (Cancel)\n", sNames[g_saverStyle % 3], cNames[g_saverColor % 10]);
        g_con.ClearNoRender(); g_con.Display(buf);
        ZeroMemory(&st, sizeof(st)); WORD btn = (XInputGetState(0, &st) == ERROR_SUCCESS) ? st.Gamepad.wButtons : 0; WORD prs = btn & ~prev; prev = btn;
        if (prs & (XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_DPAD_LEFT)) g_saverStyle = (g_saverStyle + 2) % 3;
        if (prs & (XINPUT_GAMEPAD_RIGHT_SHOULDER | XINPUT_GAMEPAD_DPAD_RIGHT)) g_saverStyle = (g_saverStyle + 1) % 3;
        if (prs & (XINPUT_GAMEPAD_Y | XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN)) g_saverColor = (g_saverColor + 1) % 10;
        if (prs & XINPUT_GAMEPAD_X) { ShowRainbowCelebration(NULL, NULL, false, false); prev = 0; }
        if (prs & XINPUT_GAMEPAD_A) { SaveSaverSettings(); WaitButtonRelease(); return; }
        if (prs & XINPUT_GAMEPAD_B) { g_saverStyle = origStyle; g_saverColor = origColor; WaitButtonRelease(); return; }
        Sleep(40);
    }
}
int main() {
    MountDrives();
    InitConsoleWithEmbeddedFont();
    if (RunAuroraTargetIfPresent()) return 0;

    AppFolders cfg;
    LoadAppFolders(cfg);
    LoadSaverSettings();
    {
        std::vector<QueueItem> savedQ; std::vector<bool> savedDone; std::string savedDrive; int savedMode = 0;
        if (LoadSavedQueue(savedQ, savedDone, savedDrive, savedMode)) {
            size_t doneCnt = 0; for (size_t i = 0; i < savedDone.size(); ++i) if (savedDone[i]) doneCnt++;
            std::vector<char> msg(256, 0); _snprintf(&msg.front(), 256, "Interrupted queue (%u/%u done). Resume?", (unsigned int)doneCnt, (unsigned int)savedQ.size());
            if (PromptYesNo("Resume Previous Queue?", &msg.front())) {
                ExecuteConversionBatch(savedQ, savedDone, savedDrive.c_str(), savedMode, cfg);
                ShowSaveDataNeededAlert(); ShowRainbowCelebration("RESUMED QUEUE FINISHED!", "Press A to return to OmniConvert360.");
            } else DeleteFileA(QUEUE_STATE_FILE);
        }
    }

    std::vector<std::string> pathStack;
    std::vector<QueueItem> queue;
    int destDriveIdx = 0, outMode = 0;
    const char *destDrives[] = { "Hdd1:\\", "Usb0:\\", "Usb1:\\" };
    const char *modeNames[] = { "GOD (00007000 / 00005000)", "Extracted Folder (GAMES/XGAMES)", "XISO (.iso)", "Multi-Part ZIP (.zip.001)", "All-In-One GOD Patcher" };
    int selected = 0; WORD prevButtons = 0;
    std::vector<std::string> labels, paths; std::vector<bool> isDir;
    bool dirDirty = true;

    while (true) {
        if (dirDirty) {
            labels.clear(); paths.clear(); isDir.clear();
            if (outMode == 4) {
                ScanInstalledGodTitles(destDrives[destDriveIdx], labels, paths, isDir);
            } else if (pathStack.empty()) {
                labels.push_back("[Library] Installed GOD Games (All Drives)"); paths.push_back("@LIB:GOD");     isDir.push_back(true);
                labels.push_back("[Library] Scan Folder Games (XEX / XBE)");   paths.push_back("@LIB:FOLDERS"); isDir.push_back(true);
                labels.push_back("[Library] DLC, XBLA & Title Updates");       paths.push_back("@LIB:DLC");     isDir.push_back(true);
                labels.push_back("[Library] Save Games (All Profiles)");       paths.push_back("@LIB:SAVES");   isDir.push_back(true);
                MountOpticalDrive();
                const char *roots[] = { "Hdd1:\\", "Usb0:\\", "Usb1:\\", "Cdrom0:\\" };
                for (int r = 0; r < 4; ++r) if (GetFileAttributesA(roots[r]) != INVALID_FILE_ATTRIBUTES) { labels.push_back(std::string("[Drive] ") + roots[r]); paths.push_back(roots[r]); isDir.push_back(true); }
            } else if (pathStack.back() == "@LIB:GOD") {
                ScanAllDrivesGodLibrary(labels, paths, isDir);
            } else if (pathStack.back() == "@LIB:FOLDERS") {
                ScanAllDrivesFolderGames(labels, paths, isDir);
            } else if (pathStack.back() == "@LIB:DLC") {
                ScanAllDrivesDlcLibrary(labels, paths, isDir);
            } else if (pathStack.back() == "@LIB:SAVES") {
                ScanAllDrivesSavesLibrary(labels, paths, isDir);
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
                                        if (!(fdc.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && (fdc.nFileSizeLow == 0xB000 || fdc.nFileSizeLow == 0xA000)) {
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
                            bool isIso = (len > 4 && _stricmp(fd.cFileName + len - 4, ".iso") == 0) ||
                                         (len > 5 && _stricmp(fd.cFileName + len - 5, ".xiso") == 0) ||
                                         (len > 8 && _stricmp(fd.cFileName + len - 8, ".iso.001") == 0) ||
                                         (len > 8 && _stricmp(fd.cFileName + len - 8, ".iso.000") == 0) ||
                                         (len > 7 && _stricmp(fd.cFileName + len - 7, ".iso.00") == 0);
                            bool isGod = (fd.nFileSizeHigh == 0 && (fd.nFileSizeLow == 0xB000 || fd.nFileSizeLow == 0xA000) && GetFileAttributesA((child + ".data").c_str()) != INVALID_FILE_ATTRIBUTES);
                            if (isIso) { labels.push_back(std::string("[ISO] ") + fd.cFileName); paths.push_back(child); isDir.push_back(false); }
                            else if (IsSupportedArchiveFile(fd.cFileName)) { labels.push_back(std::string("[ARC] ") + fd.cFileName); paths.push_back(child); isDir.push_back(false); }
                            else if (isGod) { labels.push_back(std::string("[GOD] ") + fd.cFileName); paths.push_back(child); isDir.push_back(false); }
                            else if ((fd.nFileSizeHigh > 0 || fd.nFileSizeLow >= 0xA000) && strchr(fd.cFileName, '.') == NULL) {
                                FILE *sf = fopen(child.c_str(), "rb");
                                if (sf) {
                                    std::vector<unsigned char> sb(0x1800, 0);
                                    size_t sr = fread(&sb.front(), 1, 0x1800, sf);
                                    fclose(sf);
                                    if (sr >= 0x1712 && (memcmp(&sb.front(), "CON ", 4) == 0 || memcmp(&sb.front(), "LIVE", 4) == 0 || memcmp(&sb.front(), "PIRS", 4) == 0)) {
                                        labels.push_back(std::string("[STFS] ") + ReadGodDisplayName(&sb.front(), sr, fd.cFileName));
                                        paths.push_back(child); isDir.push_back(false);
                                    }
                                }
                            }
                        }
                    } while (FindNextFileA(h, &fd)); FindClose(h);
                }
            }
            dirDirty = false;
        }
        if (selected >= (int)labels.size()) selected = labels.empty() ? 0 : (int)labels.size() - 1;
        if (selected < 0) selected = 0;

        std::string browseStr;
        if (outMode == 4) {
            browseStr = std::string(destDrives[destDriveIdx]) + "Content\\0000000000000000";
        } else if (pathStack.empty()) {
            browseStr = "Select Library or Source Drive";
        } else if (pathStack.back() == "@LIB:GOD") {
            browseStr = "Library: Installed GOD Games";
        } else if (pathStack.back() == "@LIB:FOLDERS") {
            browseStr = "Library: Folder Games (XEX / XBE)";
        } else if (pathStack.back() == "@LIB:DLC") {
            browseStr = "Library: DLC, XBLA & Title Updates";
        } else if (pathStack.back() == "@LIB:SAVES") {
            browseStr = "Library: Save Games (Auto -> ZIP)";
        } else {
            browseStr = pathStack.back();
        }
        char hdrBuf[1024];
        _snprintf(hdrBuf, sizeof(hdrBuf), "OmniConvert360 All-in-One Converter | Queued: %u\nMode [LB/RB]: %s\n\x90" "Dest [Y]:\x9D" " %s\nBrowse: %s\n\n",
                  (unsigned int)queue.size(), modeNames[outMode], destDrives[destDriveIdx], browseStr.c_str());
        std::string frame = hdrBuf;
        if (labels.empty()) frame += (outMode == 4) ? "  (No installed GOD titles found on this drive)\n" : "  (No folders, .iso, archives, or GOD headers here)\n";
        else {
            int start = selected > 9 ? selected - 9 : 0, end = std::min<int>((int)labels.size(), start + 13);
            for (int i = start; i < end; ++i) { if (i == selected) { frame += "\x8F> "; frame += labels[i]; frame += "\x9D\n"; } else { frame += "  "; frame += labels[i]; frame += "\n"; } }
        }
        char ftrBuf[512];
        if (outMode == 4) {
            _snprintf(ftrBuf, sizeof(ftrBuf), "\n\x81" "A: Patcher Tools\x9D" "  \x8F" "X: Batch Tools\x9D" "  \x84" "START: Go (%u)\x9D" "  \x85" "BACK: Saver\x9D" "  \x8D" "B: Exit\x9D" "\n", (unsigned int)queue.size());
        } else {
            _snprintf(ftrBuf, sizeof(ftrBuf), "\n\x81" "A: Open/Queue\x9D" "  \x8F" "X: Folder\x9D" "  \x84" "START: Go (%u)\x9D" "  \x85" "BACK: Saver\x9D" "  \x8D" "B: Back\x9D" "\n", (unsigned int)queue.size());
        }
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
            if (prs & XINPUT_GAMEPAD_Y) { destDriveIdx = (destDriveIdx + 1) % 3; dirDirty = true; break; }
            if (prs & XINPUT_GAMEPAD_BACK) { ShowScreensaverSettingsMenu(); dirDirty = true; break; }
            if (btn != 0 || abs(st.Gamepad.sThumbLX) > 16000 || abs(st.Gamepad.sThumbLY) > 16000 || st.Gamepad.bLeftTrigger > 60 || st.Gamepad.bRightTrigger > 60) idleStart = GetTickCount();
            else if ((GetTickCount() - idleStart) > 60000U) { ShowRainbowCelebration(NULL, NULL, false, false); dirDirty = true; break; }

            if (prs & XINPUT_GAMEPAD_B) {
                if (outMode == 4 || pathStack.empty()) return 0;
                pathStack.pop_back(); selected = 0; dirDirty = true; break;
            }
            if (outMode == 4 && (prs & XINPUT_GAMEPAD_X) && !paths.empty()) {
                RunBatchGodPatchMenu(paths, labels, dirDirty);
                break;
            }
            if (!labels.empty() && ((prs & XINPUT_GAMEPAD_A) || (outMode != 4 && !pathStack.empty() && isDir[selected] && (prs & XINPUT_GAMEPAD_X)))) {
                bool queueFolder = (prs & XINPUT_GAMEPAD_X) != 0;
                bool isCdrom = (_strnicmp(paths[selected].c_str(), "Cdrom0", 6) == 0);
                if (isDir[selected] && !queueFolder && !isCdrom) { pathStack.push_back(paths[selected]); selected = 0; dirDirty = true; break; }
                const char *nm = strrchr(paths[selected].c_str(), '\\');
                std::string disp = isCdrom ? "Xbox Optical Disc (Cdrom0)" : (nm && *(nm + 1) ? (nm + 1) : paths[selected]);
                if ((!pathStack.empty() && strncmp(pathStack.back().c_str(), "@LIB:", 5) == 0) || strncmp(labels[selected].c_str(), "[STFS] ", 7) == 0) {
                    std::string cleanLbl = labels[selected];
                    size_t rb = cleanLbl.find("] ");
                    if (rb != std::string::npos) cleanLbl = cleanLbl.substr(rb + 2);
                    const char *drvTags[] = { " [Hdd1]", " [Usb0]", " [Usb1]" };
                    for (int dt = 0; dt < 3; ++dt) {
                        size_t tl = strlen(drvTags[dt]);
                        if (cleanLbl.size() > tl && _stricmp(cleanLbl.c_str() + cleanLbl.size() - tl, drvTags[dt]) == 0) {
                            cleanLbl.resize(cleanLbl.size() - tl);
                            break;
                        }
                    }
                    if (!cleanLbl.empty()) disp = cleanLbl;
                }
                QueueItem qi;
                qi.sourcePath = paths[selected];
                qi.displayName = disp;
                qi.deleteAfter = false;
                qi.itemMode = (!pathStack.empty() && pathStack.back() == "@LIB:SAVES") ? 3 : outMode;
                if (outMode == 4) {
                    if (!RunGodPatchToolSubmenu(qi.sourcePath, labels[selected], qi, dirDirty)) break;
                }
                bool dup = false;
                for (size_t k = 0; k < queue.size(); ++k) {
                    if (queue[k].itemMode == qi.itemMode && _stricmp(queue[k].sourcePath.c_str(), qi.sourcePath.c_str()) == 0) { dup = true; break; }
                }
                if (dup) break;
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
                ShowRainbowCelebration("ALL QUEUED ITEMS FINISHED!", "Press A to return to OmniConvert360.");
                dirDirty = true; break;
            }
            Sleep(40);
        }
    }
}


















