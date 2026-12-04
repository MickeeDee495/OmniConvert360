/*
 * Xbox 360 SDK headers are intentionally available only for the Xbox build.
 * This keeps the source parseable by host-side editors without installed
 * Xbox 360 SDK include files (which provide xtl.h and xboxverp.h).
 */
#ifdef _XBOX
#include <xtl.h>
#include <xcompress.h>
#include <xgraphics.h>
#include <d3dx9.h>
#else
#if defined(_WIN32) && defined(__has_include)
#if __has_include(<windows.h>)
#include <windows.h>
#endif
#if __has_include(<d3d9.h>)
#include <d3d9.h>
#endif
#elif defined(_WIN32)
#include <windows.h>
#include <d3d9.h>
#endif
#endif
#include <stdint.h>
#ifndef INVALID_FILE_ATTRIBUTES
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "title_db.h"
#include <ctype.h>
#include <vector>
#include <string>
#include <algorithm>
#include "god_engine.h"
extern "C" {
#include "../X-Store/miniz/miniz.h"
}
extern void LogPrintf(const char *fmt, ...);
std::vector<std::string> g_needSaveTitles;
extern IDirect3DDevice9 *g_pSharedD3DDevice;

extern "C" {
    typedef struct _XECRYPT_SHA_STATE {
        DWORD count;
        DWORD state[5];
        BYTE buffer[64];
    } XECRYPT_SHA_STATE, *PXECRYPT_SHA_STATE;

    VOID WINAPI XeCryptShaInit(PXECRYPT_SHA_STATE pShaState);
    VOID WINAPI XeCryptShaUpdate(PXECRYPT_SHA_STATE pShaState, const BYTE *pbInp, DWORD cbInp);
    VOID WINAPI XeCryptShaFinal(PXECRYPT_SHA_STATE pShaState, BYTE *pbOut, DWORD cbOut);
    typedef struct _XECRYPT_AES_STATE {
        BYTE keytabenc[11][4][4];
        BYTE keytabdec[11][4][4];
    } XECRYPT_AES_STATE, *PXECRYPT_AES_STATE;

    VOID WINAPI XeCryptAesKey(PXECRYPT_AES_STATE pAesState, const BYTE *pbKey);
    VOID WINAPI XeCryptAesEcb(PXECRYPT_AES_STATE pAesState, const BYTE *pbInp, BYTE *pbOut, BOOL fEncrypt);
    VOID WINAPI XeCryptAesCbc(PXECRYPT_AES_STATE pAesState, const BYTE *pbInp, DWORD cbInp, BYTE *pbOut, BYTE *pbFeed, BOOL fEncrypt);
}

#define SECTOR_SIZE 2048ULL
#define BLOCK_SIZE 4096ULL
#define BLOCKS_PER_SUBTABLE 204ULL
#define SUBTABLES_PER_PART 203ULL
#define DATA_BLOCKS_PER_PART (BLOCKS_PER_SUBTABLE * SUBTABLES_PER_PART)

static inline uint16_t Swap16(uint16_t v) { return _byteswap_ushort(v); }
static inline uint32_t Swap32(uint32_t v) { return _byteswap_ulong(v); }
static inline uint64_t Swap64(uint64_t v) { return _byteswap_uint64(v); }

static void ComputeSha1(const void *data, size_t len, uint8_t *outHash) {
    XECRYPT_SHA_STATE ctx;
    XeCryptShaInit(&ctx);
    XeCryptShaUpdate(&ctx, (const BYTE *)data, (DWORD)len);
    XeCryptShaFinal(&ctx, outHash, 20);
}

void ForceCreateDirectoryTree(const char *path) {
    if (!path || !*path) return;
    char tmp[512];
    strncpy(tmp, path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';
    for (char *p = tmp; *p; ++p) {
        if (*p == '/') *p = '\\';
        if (*p == '\\' && p > tmp && *(p - 1) != ':') {
            *p = '\0';
            CreateDirectoryA(tmp, NULL);
            *p = '\\';
        }
    }
    CreateDirectoryA(tmp, NULL);
}

bool DeletePathRecursive(const char *path) {
    DWORD attr = GetFileAttributesA(path);
    if (attr == INVALID_FILE_ATTRIBUTES) return false;
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        return DeleteFileA(path) != FALSE;
    }
    std::string pattern = std::string(path) + "\\*";
    WIN32_FIND_DATAA fd;
    HANDLE hFind = FindFirstFileA(pattern.c_str(), &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
            std::string child = std::string(path) + "\\" + fd.cFileName;
            DeletePathRecursive(child.c_str());
        } while (FindNextFileA(hFind, &fd));
        FindClose(hFind);
    }
    return RemoveDirectoryA(path) != FALSE;
}

class DiscStream {
public:
    virtual ~DiscStream() {}
    virtual uint64_t TotalBytes() const = 0;
    virtual bool ReadBytes(uint64_t offset, void *buf, size_t len) = 0;
};

struct IsoSegment {
    HANDLE hFile;
    uint64_t startByte;
    uint64_t length;
};

class SplitIsoStream : public DiscStream {
    std::vector<IsoSegment> segs;
    uint64_t baseOffset;
    uint64_t totalDataSize;

    static bool GetFileSize64(HANDLE h, uint64_t &outSize) {
        LARGE_INTEGER li;
        if (!GetFileSizeEx(h, &li)) return false;
        outSize = (uint64_t)li.QuadPart;
        return true;
    }

public:
    SplitIsoStream() : baseOffset(0), totalDataSize(0) {}
    ~SplitIsoStream() {
        for (size_t i = 0; i < segs.size(); ++i) {
            if (segs[i].hFile != INVALID_HANDLE_VALUE) CloseHandle(segs[i].hFile);
        }
    }

    bool Open(const char *firstPath) {
        std::string p = firstPath;
        uint64_t cursor = 0;

        size_t dotPos = p.find_last_of('.');
        bool isNumberedSplit = false;
        std::string prefix;
        int startIdx = 1;
        int width = 3;

        if (dotPos != std::string::npos && p.size() - dotPos - 1 >= 2) {
            std::string ext = p.substr(dotPos + 1);
            bool allDigits = true;
            for (size_t i = 0; i < ext.size(); ++i) {
                if (!isdigit((unsigned char)ext[i])) { allDigits = false; break; }
            }
            if (allDigits) {
                isNumberedSplit = true;
                prefix = p.substr(0, dotPos + 1);
                startIdx = atoi(ext.c_str());
                width = (int)ext.size();
            }
        }

        if (isNumberedSplit) {
            for (int idx = startIdx; idx < 999; ++idx) {
                char segPath[512];
                _snprintf(segPath, sizeof(segPath), "%s%0*d", prefix.c_str(), width, idx);
                HANDLE h = CreateFileA(segPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                if (h == INVALID_HANDLE_VALUE) break;
                uint64_t sz = 0;
                if (!GetFileSize64(h, sz) || sz == 0) { CloseHandle(h); break; }
                IsoSegment s = { h, cursor, sz };
                segs.push_back(s);
                cursor += sz;
            }
        } else {
            HANDLE h = CreateFileA(firstPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h == INVALID_HANDLE_VALUE) return false;
            uint64_t sz = 0;
            if (!GetFileSize64(h, sz) || sz == 0) { CloseHandle(h); return false; }
            IsoSegment s = { h, 0, sz };
            segs.push_back(s);
            cursor = sz;
        }

        if (segs.empty()) return false;
        totalDataSize = cursor;

        const uint64_t offsets[4] = { 0ULL, 0x2080000ULL, 0xFD90000ULL, 0x18300000ULL };
        char magic[20] = {0};
        for (size_t i = 0; i < 4; ++i) {
            if (cursor > offsets[i] + 32 * SECTOR_SIZE + 20) {
                if (ReadRaw(offsets[i] + 32 * SECTOR_SIZE, magic, 20) && memcmp(magic, "MICROSOFT*XBOX*MEDIA", 20) == 0) {
                    baseOffset = offsets[i];
                    totalDataSize = cursor - baseOffset;
                    return true;
                }
            }
        }
        return false;
    }

    bool ReadRaw(uint64_t absOffset, void *buf, size_t len) {
        uint8_t *dst = (uint8_t *)buf;
        size_t rem = len;
        uint64_t pos = absOffset;

        for (size_t i = 0; i < segs.size() && rem > 0; ++i) {
            if (pos >= segs[i].startByte + segs[i].length) continue;
            uint64_t localOff = pos - segs[i].startByte;
            uint64_t avail = segs[i].length - localOff;
            size_t toRead = rem < avail ? rem : (size_t)avail;

            LARGE_INTEGER li;
            li.QuadPart = (LONGLONG)localOff;
            if (!SetFilePointerEx(segs[i].hFile, li, NULL, FILE_BEGIN)) return false;
            DWORD readBytes = 0;
            if (!ReadFile(segs[i].hFile, dst, (DWORD)toRead, &readBytes, NULL) || readBytes != (DWORD)toRead) return false;

            dst += toRead;
            pos += toRead;
            rem -= toRead;
        }
        return rem == 0;
    }

    uint64_t TotalBytes() const { return totalDataSize; }

    bool ReadBytes(uint64_t offset, void *buf, size_t len) {
        memset(buf, 0, len);
        if (offset >= totalDataSize) return true;
        size_t toRead = len;
        if (offset + toRead > totalDataSize) toRead = (size_t)(totalDataSize - offset);
        return ReadRaw(baseOffset + offset, buf, toRead);
    }
};

struct VEntry {
    std::string name;
    std::string hostPath;
    bool isDir;
    uint32_t size;
    uint32_t startSector;
    std::vector<VEntry> children;
    std::vector<uint8_t> dirTable;
};

static bool VEntryLess(const VEntry &a, const VEntry &b) {
    size_t n = a.name.size() < b.name.size() ? a.name.size() : b.name.size();
    for (size_t i = 0; i < n; ++i) {
        unsigned char ca = (unsigned char)toupper((unsigned char)a.name[i]);
        unsigned char cb = (unsigned char)toupper((unsigned char)b.name[i]);
        if (ca != cb) return ca < cb;
    }
    return a.name.size() < b.name.size();
}

static void ScanDirWin32(const std::string &dirPath, VEntry &rootNode, GodLogCallback logFn) {
    WIN32_FIND_DATAA *pfd = (WIN32_FIND_DATAA *)malloc(sizeof(WIN32_FIND_DATAA));
    if (!pfd) return;
    std::vector<VEntry *> q;
    rootNode.hostPath = dirPath;
    q.push_back(&rootNode);

    for (size_t idx = 0; idx < q.size(); ++idx) {
        if (logFn && (idx % 20 == 0)) logFn("  Scanning folder %u / %u...\n", (unsigned int)(idx + 1), (unsigned int)q.size());
        VEntry *cur = q[idx];
        std::string pattern = cur->hostPath;
        if (!pattern.empty() && pattern[pattern.size() - 1] != '\\') pattern += "\\";
        pattern += "*";

        HANDLE hFind = FindFirstFileA(pattern.c_str(), pfd);
        if (hFind == INVALID_HANDLE_VALUE) continue;
        do {
            if (strcmp(pfd->cFileName, ".") == 0 || strcmp(pfd->cFileName, "..") == 0) continue;
            if (idx == 0 && (_stricmp(pfd->cFileName, "$SystemUpdate") == 0 || _stricmp(pfd->cFileName, "$$ystemUpdate") == 0 || _stricmp(pfd->cFileName, "Content") == 0)) continue;
            std::string childPath = cur->hostPath;
            if (!childPath.empty() && childPath[childPath.size() - 1] != '\\') childPath += "\\";
            childPath += pfd->cFileName;

            VEntry child;
            child.name = pfd->cFileName;
            child.hostPath = childPath;
            child.isDir = (pfd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            child.size = child.isDir ? 0 : pfd->nFileSizeLow;
            child.startSector = 0;
            cur->children.push_back(child);
        } while (FindNextFileA(hFind, pfd));
        FindClose(hFind);
        std::sort(cur->children.begin(), cur->children.end(), VEntryLess);
        for (size_t c = 0; c < cur->children.size(); ++c) {
            if (cur->children[c].isDir) q.push_back(&cur->children[c]);
        }
    }
    free(pfd);
}

static void BuildDirTableIterative(const std::vector<VEntry> &items, std::vector<uint8_t> &buf, std::vector<uint32_t> &sectorPatchOffsets) {
    if (items.empty()) return;
    struct Range { int lo, hi; uint32_t parentLinkOff; };
    std::vector<Range> stk;
    Range r0 = { 0, (int)items.size() - 1, 0xFFFFFFFFU };
    stk.push_back(r0);
    while (!stk.empty()) {
        Range cur = stk.back(); stk.pop_back();
        if (cur.lo > cur.hi) continue;
        int mid = (cur.lo + cur.hi) / 2;
        size_t entryPos = buf.size();
        uint8_t nameLen = (uint8_t)std::min<size_t>(items[mid].name.size(), 255);
        size_t recSize = (14 + nameLen + 3) & ~3U;
        if ((entryPos / SECTOR_SIZE) != ((entryPos + recSize - 1) / SECTOR_SIZE)) {
            size_t nextSec = ((entryPos / SECTOR_SIZE) + 1) * (size_t)SECTOR_SIZE;
            buf.resize(nextSec, 0xFF);
            entryPos = buf.size();
        }
        uint16_t myDwordOff = (uint16_t)(entryPos / 4);
        if (cur.parentLinkOff != 0xFFFFFFFFU) {
            buf[cur.parentLinkOff + 0] = (uint8_t)(myDwordOff & 0xFF);
            buf[cur.parentLinkOff + 1] = (uint8_t)((myDwordOff >> 8) & 0xFF);
        }
        buf.resize(entryPos + recSize, 0xFF);
        uint8_t *p = &buf[entryPos];
        memset(p, 0, 14);
        p[12] = items[mid].isDir ? 0x10 : 0x20;
        p[13] = nameLen;
        memcpy(p + 14, items[mid].name.data(), nameLen);
        sectorPatchOffsets[mid] = (uint32_t)(entryPos + 4);
        uint32_t sz = items[mid].size;
        p[8] = (uint8_t)(sz & 0xFF); p[9] = (uint8_t)((sz >> 8) & 0xFF);
        p[10] = (uint8_t)((sz >> 16) & 0xFF); p[11] = (uint8_t)((sz >> 24) & 0xFF);
        if (mid + 1 <= cur.hi) { Range rr = { mid + 1, cur.hi, (uint32_t)(entryPos + 2) }; stk.push_back(rr); }
        if (cur.lo <= mid - 1) { Range rl = { cur.lo, mid - 1, (uint32_t)(entryPos + 0) }; stk.push_back(rl); }
    }
}

struct VExtent {
    uint64_t startByte;
    uint64_t length;
    int type;
    const VEntry *entry;
};

extern "C" {
    typedef struct _XBOX_ANSI_STR { USHORT Length; USHORT MaximumLength; PCHAR Buffer; } XBOX_ANSI_STR;
    typedef struct _XBOX_OBJ_ATTR { HANDLE RootDirectory; XBOX_ANSI_STR *ObjectName; ULONG Attributes; } XBOX_OBJ_ATTR;
    typedef struct _XBOX_IOSB { LONG Status; ULONG Information; } XBOX_IOSB;
    LONG WINAPI NtOpenFile(PHANDLE FileHandle, ACCESS_MASK DesiredAccess, XBOX_OBJ_ATTR *ObjectAttributes, XBOX_IOSB *IoStatusBlock, ULONG ShareAccess, ULONG OpenOptions);
    LONG WINAPI NtReadFile(HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine, PVOID ApcContext, XBOX_IOSB *IoStatusBlock, PVOID Buffer, ULONG Length, PLARGE_INTEGER ByteOffset);
    LONG WINAPI NtClose(HANDLE Handle);
}

class RawCdromStream : public DiscStream {
    HANDLE hDev;
    uint64_t partBase;
    uint64_t partBytes;
    uint8_t *secCache;
    uint64_t cacheStart;
    size_t cacheLen;
    bool ReadRawAligned(uint64_t devOff, void *dst, size_t len) {
        LARGE_INTEGER li; li.QuadPart = (LONGLONG)devOff;
        XBOX_IOSB iosb; iosb.Status = 0; iosb.Information = 0;
        LONG st = NtReadFile(hDev, NULL, NULL, NULL, &iosb, dst, (ULONG)len, &li);
        return (st >= 0 && iosb.Information == (ULONG)len);
    }
public:
    RawCdromStream() : hDev(INVALID_HANDLE_VALUE), partBase(0), partBytes(8500ULL * 1024ULL * 1024ULL), secCache(NULL), cacheStart(0), cacheLen(0) {}
    ~RawCdromStream() { if (hDev != INVALID_HANDLE_VALUE) NtClose(hDev); if (secCache) _aligned_free(secCache); }
    bool Open(GodLogCallback logFn) {
        char devName[] = "\\Device\\Cdrom0";
        XBOX_ANSI_STR sDev = { (USHORT)strlen(devName), (USHORT)strlen(devName) + 1, devName };
        XBOX_OBJ_ATTR oa = { NULL, &sDev, 0x40 };
        XBOX_IOSB iosb = { 0, 0 };
        HANDLE h = INVALID_HANDLE_VALUE;
        LONG st = NtOpenFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &iosb, FILE_SHARE_READ | FILE_SHARE_WRITE, 0x20 | 0x40);
        if (st < 0 || h == INVALID_HANDLE_VALUE) {
            if (logFn) logFn("  NtOpenFile(\\Device\\Cdrom0) failed: 0x%08X\n", (unsigned int)st);
            return false;
        }
        hDev = h;
        secCache = (uint8_t *)_aligned_malloc(65536, 2048);
        if (!secCache) return false;
        uint64_t probes[] = { 0x00000000ULL, 0x02080000ULL, 0x0FD90000ULL, 0x18300000ULL };
        const char *names[] = { "XISO", "XGD3", "XGD2", "XGD1" };
        for (int p = 0; p < 4; ++p) {
            if (ReadRawAligned(probes[p] + 32ULL * 2048ULL, secCache, 2048) && memcmp(secCache, "MICROSOFT*XBOX*MEDIA", 20) == 0) {
                partBase = probes[p];
                cacheStart = probes[p] + 32ULL * 2048ULL;
                cacheLen = 2048;
                if (logFn) logFn("Detected retail %s game partition on optical disc!\n", names[p]);
                return true;
            }
        }
        if (logFn) logFn("  No Xbox game partition signature found on Cdrom0.\n");
        return false;
    }
    uint64_t TotalBytes() const { return partBytes; }
    bool ReadBytes(uint64_t offset, void *buf, size_t len) {
        memset(buf, 0, len);
        uint8_t *dst = (uint8_t *)buf;
        size_t rem = len;
        while (rem > 0) {
            uint64_t devOff = partBase + offset;
            if (devOff < cacheStart || devOff >= cacheStart + cacheLen) {
                uint64_t alignedOff = devOff & ~2047ULL;
                if (!ReadRawAligned(alignedOff, secCache, 65536)) {
                    if (!ReadRawAligned(alignedOff, secCache, 2048)) return false;
                    cacheStart = alignedOff; cacheLen = 2048;
                } else {
                    cacheStart = alignedOff; cacheLen = 65536;
                }
            }
            size_t offInCache = (size_t)(devOff - cacheStart);
            size_t avail = cacheLen - offInCache;
            size_t take = rem < avail ? rem : avail;
            memcpy(dst, secCache + offInCache, take);
            dst += take; offset += take; rem -= take;
        }
        return true;
    }
};

class VirtualFolderStream : public DiscStream {
    VEntry root;
    uint8_t *headerSectors;
    std::vector<VExtent> extents;
    uint64_t totalBytes;
    HANDLE cachedHandle;
    std::string cachedPath;
    uint8_t *seqCache;
    uint64_t seqCacheStart;
    size_t seqCacheLen;

    uint8_t rootMediaId[16];
    bool hasRootMediaId;

    void DetectRootMediaId() {
        hasRootMediaId = false;
        memset(rootMediaId, 0, 16);
        for (size_t i = 0; i < root.children.size(); ++i) {
            if (!root.children[i].isDir && _stricmp(root.children[i].name.c_str(), "default.xex") == 0) {
                FILE *f = fopen(root.children[i].hostPath.c_str(), "rb");
                if (f) {
                    uint8_t h[0x400] = {0};
                    size_t nr = fread(h, 1, sizeof(h), f);
                    fclose(f);
                    if (nr >= 0x100 && memcmp(h, "XEX2", 4) == 0) {
                        uint32_t cOff = ((uint32_t)h[0x10] << 24) | ((uint32_t)h[0x11] << 16) | ((uint32_t)h[0x12] << 8) | (uint32_t)h[0x13];
                        if (cOff + 0x164 <= nr) {
                            memcpy(rootMediaId, h + cOff + 0x154, 16);
                            hasRootMediaId = true;
                        }
                    }
                }
                break;
            }
        }
    }

    void PatchSecondaryXexBuffer(const VEntry *ent, uint64_t srcOff, uint8_t *dstPtr, size_t chunk) {
        if (!hasRootMediaId || !ent || srcOff >= 0x400) return;
        size_t nlen = ent->name.size();
        if (nlen <= 4 || _stricmp(ent->name.c_str() + nlen - 4, ".xex") != 0 || _stricmp(ent->name.c_str(), "default.xex") == 0) return;
        FILE *f = fopen(ent->hostPath.c_str(), "rb");
        if (!f) return;
        uint8_t h[0x400] = {0};
        size_t nr = fread(h, 1, sizeof(h), f);
        fclose(f);
        if (nr >= 0x100 && memcmp(h, "XEX2", 4) == 0) {
            uint32_t cOff = ((uint32_t)h[0x10] << 24) | ((uint32_t)h[0x11] << 16) | ((uint32_t)h[0x12] << 8) | (uint32_t)h[0x13];
            if (cOff + 0x16C <= nr) {
                memcpy(h + cOff + 0x154, rootMediaId, 16);
                memset(h + cOff + 0x168, 0xFF, 4);
                size_t endCopy = std::min<size_t>(nr, (size_t)(srcOff + chunk));
                if (endCopy > (size_t)srcOff) {
                    memcpy(dstPtr, h + (size_t)srcOff, endCopy - (size_t)srcOff);
                }
            }
        }
    }

    void LayoutAllIterative(VEntry &rootNode, uint32_t &curSector) {
        std::vector<VEntry *> dirs;
        dirs.push_back(&rootNode);
        for (size_t d = 0; d < dirs.size(); ++d) {
            VEntry &node = *dirs[d];
            if (node.children.empty()) {
                node.dirTable.resize(2048, 0);
                node.startSector = curSector;
                node.size = 2048;
                VExtent ex = { (uint64_t)curSector * SECTOR_SIZE, 2048, 1, &node };
                extents.push_back(ex);
                curSector += 1;
                continue;
            }
            std::vector<uint32_t> patchOffs(node.children.size(), 0);
            BuildDirTableIterative(node.children, node.dirTable, patchOffs);
            size_t padded = (node.dirTable.size() + 2047) & ~2047U;
            node.dirTable.resize(padded, 0xFF);
            node.startSector = curSector;
            node.size = (uint32_t)padded;
            VExtent ex = { (uint64_t)curSector * SECTOR_SIZE, padded, 1, &node };
            extents.push_back(ex);
            curSector += (uint32_t)(padded / SECTOR_SIZE);

            for (size_t i = 0; i < node.children.size(); ++i) {
                if (node.children[i].isDir) {
                    dirs.push_back(&node.children[i]);
                } else {
                    node.children[i].startSector = curSector;
                    uint32_t secCount = (node.children[i].size + 2047) / 2048;
                    if (secCount == 0) secCount = 1;
                    if (node.children[i].size > 0) {
                        VExtent fex = { (uint64_t)curSector * SECTOR_SIZE, node.children[i].size, 2, &node.children[i] };
                        extents.push_back(fex);
                    }
                    curSector += secCount;
                }
            }
        }
        for (size_t d = 0; d < dirs.size(); ++d) {
            VEntry &node = *dirs[d];
            if (node.children.empty()) continue;
            std::vector<uint32_t> patchOffs(node.children.size(), 0);
            node.dirTable.clear();
            BuildDirTableIterative(node.children, node.dirTable, patchOffs);
            size_t padded = (node.dirTable.size() + 2047) & ~2047U;
            node.dirTable.resize(padded, 0xFF);
            for (size_t i = 0; i < node.children.size(); ++i) {
                uint32_t st = node.children[i].startSector;
                uint32_t po = patchOffs[i];
                node.dirTable[po + 0] = (uint8_t)(st & 0xFF);
                node.dirTable[po + 1] = (uint8_t)((st >> 8) & 0xFF);
                node.dirTable[po + 2] = (uint8_t)((st >> 16) & 0xFF);
                node.dirTable[po + 3] = (uint8_t)((st >> 24) & 0xFF);
            }
        }
    }

public:
    VirtualFolderStream(const std::string &folder, GodLogCallback logFn = NULL) : headerSectors((uint8_t *)calloc(1, 33 * 2048)), cachedHandle(INVALID_HANDLE_VALUE), seqCache(NULL), seqCacheStart(0), seqCacheLen(0) {
        if (!headerSectors) return;
        root.isDir = true;
        ScanDirWin32(folder, root, logFn); if (logFn) logFn("  Building XISO layout (%u folders)...\n", (unsigned int)root.children.size());
        uint32_t curSector = 33;
        LayoutAllIterative(root, curSector);

        uint8_t *sec32 = headerSectors + (32 * 2048);
        memcpy(sec32, "MICROSOFT*XBOX*MEDIA", 20);
        *(uint32_t *)(sec32 + 20) = Swap32(root.startSector);
        *(uint32_t *)(sec32 + 24) = Swap32(root.size);
        memcpy(sec32 + 2028, "MICROSOFT*XBOX*MEDIA", 20);
        totalBytes = (uint64_t)curSector * SECTOR_SIZE;
    }

    ~VirtualFolderStream() { if (headerSectors) free(headerSectors); if (cachedHandle != INVALID_HANDLE_VALUE) CloseHandle(cachedHandle); if (seqCache) free(seqCache); }
    uint64_t TotalBytes() const { return totalBytes; }

    bool ReadBytes(uint64_t offset, void *buf, size_t len) {
        memset(buf, 0, len);
        if (offset >= totalBytes) return true;
        uint8_t *dst = (uint8_t *)buf;
        uint64_t end = std::min<uint64_t>(offset + len, totalBytes);

        if (offset < (33ULL * 2048ULL)) {
            uint64_t hEnd = std::min<uint64_t>(end, (33ULL * 2048ULL));
            memcpy(dst, headerSectors + offset, (size_t)(hEnd - offset));
        }

        size_t lo = 0, hi = extents.size(), startIdx = extents.size();
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (extents[mid].startByte + extents[mid].length <= offset) lo = mid + 1;
            else { startIdx = mid; hi = mid; }
        }
        for (size_t i = startIdx; i < extents.size(); ++i) {
            const VExtent &ex = extents[i];
            if (ex.startByte + ex.length <= offset) continue;
            if (ex.startByte >= end) break;
            uint64_t s = std::max<uint64_t>(offset, ex.startByte);
            uint64_t e = std::min<uint64_t>(end, ex.startByte + ex.length);
            size_t chunk = (size_t)(e - s);
            size_t dstOff = (size_t)(s - offset);
            uint64_t srcOff = s - ex.startByte;

            if (ex.type == 1) {
                memcpy(dst + dstOff, &ex.entry->dirTable[(size_t)srcOff], chunk);
            } else if (ex.type == 2) {
                if (cachedPath != ex.entry->hostPath) {
                    if (cachedHandle != INVALID_HANDLE_VALUE) { CloseHandle(cachedHandle); cachedHandle = INVALID_HANDLE_VALUE; }
                    cachedPath = ex.entry->hostPath;
                    seqCacheLen = 0;
                    cachedHandle = CreateFileA(cachedPath.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
                    if (cachedHandle == INVALID_HANDLE_VALUE) return false;
                }
                if (!seqCache) seqCache = (uint8_t *)malloc(65536);
                if (seqCache && chunk <= 65536) {
                    if (srcOff < seqCacheStart || srcOff + chunk > seqCacheStart + seqCacheLen) {
                        LARGE_INTEGER li; li.QuadPart = (LONGLONG)srcOff;
                        SetFilePointerEx(cachedHandle, li, NULL, FILE_BEGIN);
                        DWORD rb = 0;
                        ReadFile(cachedHandle, seqCache, 65536, &rb, NULL);
                        seqCacheStart = srcOff;
                        seqCacheLen = (size_t)rb;
                    }
                    if (srcOff >= seqCacheStart && srcOff + chunk <= seqCacheStart + seqCacheLen) {
                        memcpy(dst + dstOff, seqCache + (size_t)(srcOff - seqCacheStart), chunk);
                    } else {
                        LARGE_INTEGER li; li.QuadPart = (LONGLONG)srcOff;
                        SetFilePointerEx(cachedHandle, li, NULL, FILE_BEGIN);
                        DWORD rb = 0;
                        ReadFile(cachedHandle, dst + dstOff, (DWORD)chunk, &rb, NULL);
                    }
                } else {
                    LARGE_INTEGER li; li.QuadPart = (LONGLONG)srcOff;
                    SetFilePointerEx(cachedHandle, li, NULL, FILE_BEGIN);
                    DWORD rb = 0;
                    ReadFile(cachedHandle, dst + dstOff, (DWORD)chunk, &rb, NULL);
                }
            }
        }
        return true;
    }
};

struct GameMeta {
    uint32_t titleId;
    uint8_t mediaId[16];
    uint8_t discNum;
    uint8_t totalDiscs;
    uint8_t platform;
    uint8_t execType;
    wchar_t titleName[128];
    std::vector<uint8_t> pngIcon;
    GameMeta() { Reset(); }
    void Reset() {
        titleId = 0;
        memset(mediaId, 0, sizeof(mediaId));
        discNum = 1;
        totalDiscs = 1;
        platform = 0;
        execType = 0;
        memset(titleName, 0, sizeof(titleName));
        pngIcon.clear();
    }
};

struct XisoDirEntry {
    std::string name;
    uint32_t sector;
    uint32_t size;
    bool isDir;
};

static bool ListXisoDirectory(DiscStream *disc, uint32_t dirSector, uint32_t dirSize, std::vector<XisoDirEntry> &outEntries) {
    if (dirSize == 0 || dirSize > 16 * 1024 * 1024) return false;
    std::vector<uint8_t> table(dirSize);
    if (!disc->ReadBytes((uint64_t)dirSector * SECTOR_SIZE, &table[0], dirSize)) return false;

    std::vector<uint8_t> visited(dirSize / 4 + 2, 0);
    std::vector<uint32_t> stack;
    stack.push_back(0);
    while (!stack.empty()) {
        uint32_t off = stack.back();
        stack.pop_back();
        if (off == 0xFFFF * 4 || off + 14 > dirSize || visited[off / 4]) continue;
        visited[off / 4] = 1;

        uint16_t left = Swap16(*(uint16_t *)&table[off]);
        uint16_t right = Swap16(*(uint16_t *)&table[off + 2]);
        uint32_t sec = Swap32(*(uint32_t *)&table[off + 4]);
        uint32_t sz = Swap32(*(uint32_t *)&table[off + 8]);
        uint8_t attr = table[off + 12];
        uint8_t nlen = table[off + 13];
        if (off + 14 + nlen > dirSize) continue;

        if (left != 0 && left != 0xFFFF) stack.push_back((uint32_t)left * 4);
        if (right != 0 && right != 0xFFFF) stack.push_back((uint32_t)right * 4);

        if (nlen > 0) {
            XisoDirEntry ent = { std::string((const char *)&table[off + 14], nlen), sec, sz, (attr & 0x10) != 0 };
            outEntries.push_back(ent);
        }
    }
    return true;
}

static uint64_t SumNonContentBytes(DiscStream *disc, uint32_t dirSector, uint32_t dirSize, bool isRoot) {
    std::vector<XisoDirEntry> entries;
    if (!ListXisoDirectory(disc, dirSector, dirSize, entries)) return 0;
    uint64_t total = 0;
    for (size_t i = 0; i < entries.size(); ++i) {
        if (isRoot && _stricmp(entries[i].name.c_str(), "Content") == 0) continue;
        if (entries[i].isDir) total += SumNonContentBytes(disc, entries[i].sector, entries[i].size, false);
        else total += entries[i].size;
    }
    return total;
}

static bool ExtractXisoTree(DiscStream *disc, uint32_t dirSector, uint32_t dirSize, const std::string &destDir, GodLogCallback logFn) {
    std::vector<XisoDirEntry> entries;
    if (!ListXisoDirectory(disc, dirSector, dirSize, entries)) return false;
    ForceCreateDirectoryTree(destDir.c_str());

    const size_t BUF_SZ = 256 * 1024;
    uint8_t *buf = (uint8_t *)malloc(BUF_SZ);
    if (!buf) return false;

    for (size_t i = 0; i < entries.size(); ++i) {
        if (_stricmp(entries[i].name.c_str(), "$SystemUpdate") == 0 || _stricmp(entries[i].name.c_str(), "$$ystemUpdate") == 0) continue;
        std::string childDst = destDir + "\\" + entries[i].name;
        if (entries[i].isDir) {
            if (!ExtractXisoTree(disc, entries[i].sector, entries[i].size, childDst, logFn)) { free(buf); return false; }
        } else {
            if (logFn) logFn("DLC/Install: Extracting %s (%.1f MB)...\n", entries[i].name.c_str(), entries[i].size / (1024.0 * 1024.0));
            HANDLE hOut = CreateFileA(childDst.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            if (hOut == INVALID_HANDLE_VALUE) { free(buf); return false; }

            uint64_t rem = entries[i].size;
            uint64_t srcOff = (uint64_t)entries[i].sector * SECTOR_SIZE;
            while (rem > 0) {
                size_t chunk = rem > BUF_SZ ? BUF_SZ : (size_t)rem;
                DWORD written = 0;
                if (!disc->ReadBytes(srcOff, buf, chunk) || !WriteFile(hOut, buf, (DWORD)chunk, &written, NULL) || written != (DWORD)chunk) {
                    CloseHandle(hOut); free(buf); return false;
                }
                srcOff += chunk;
                rem -= chunk;
            }
            CloseHandle(hOut);
        }
    }
    free(buf);
    return true;
}

static bool FindAnyXbeInXiso(DiscStream *disc, uint32_t dirSector, uint32_t dirSize, uint32_t &outSector, uint32_t &outSize) {
    
    if (dirSize == 0 || dirSize > 16 * 1024 * 1024) return false;
    std::vector<uint8_t> table(dirSize);
    if (!disc->ReadBytes((uint64_t)dirSector * SECTOR_SIZE, &table[0], dirSize)) return false;

    bool found = false;
    uint32_t bestSize = 0;
    std::vector<uint8_t> visited(dirSize / 4 + 2, 0);
    std::vector<uint32_t> stack;
    stack.push_back(0);
    while (!stack.empty()) {
        uint32_t off = stack.back();
        stack.pop_back();
        if (off == 0xFFFF * 4 || off + 14 > dirSize || visited[off / 4]) continue;
        visited[off / 4] = 1;

        uint16_t left = Swap16(*(uint16_t *)&table[off]);
        uint16_t right = Swap16(*(uint16_t *)&table[off + 2]);
        uint32_t sec = Swap32(*(uint32_t *)&table[off + 4]);
        uint32_t sz = Swap32(*(uint32_t *)&table[off + 8]);
        uint8_t attr = table[off + 12];
        uint8_t nlen = table[off + 13];
        if (off + 14 + nlen > dirSize) continue;

        if (left != 0 && left != 0xFFFF) stack.push_back((uint32_t)left * 4);
        if (right != 0 && right != 0xFFFF) stack.push_back((uint32_t)right * 4);

        if (!(attr & 0x10) && nlen > 4 && _strnicmp((const char *)&table[off + 14 + nlen - 4], ".xbe", 4) == 0) {
            if (!found || _strnicmp((const char *)&table[off + 14], "default.xbe", nlen) == 0 || sz > bestSize) {
                found = true;
                bestSize = sz;
                outSector = sec;
                outSize = sz;
            }
        }
    }
    return found;
}

static uint16_t RdBE16(const uint8_t *p) { return ((uint16_t)(*p) << 8) | (uint16_t)*(p + 1); }
static uint32_t RdBE32(const uint8_t *p) { return ((uint32_t)(*p) << 24) | ((uint32_t)*(p + 1) << 16) | ((uint32_t)*(p + 2) << 8) | (uint32_t)*(p + 3); }
static uint32_t RdLE32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static uint32_t FindExactPngLength(const uint8_t *buf, uint32_t maxLen) {
    if (!buf || maxLen < 12) return 0;
    if (buf[0] != 0x89 || buf[1] != 0x50 || buf[2] != 0x4E || buf[3] != 0x47) return 0;
    uint64_t pos = 8;
    while (pos + 12 <= (uint64_t)maxLen) {
        uint32_t cLen = RdBE32(buf + (size_t)pos);
        const uint8_t *cType = buf + (size_t)pos + 4;
        uint64_t nextPos = pos + 12ULL + (uint64_t)cLen;
        if (nextPos > (uint64_t)maxLen) break;
        if (cType[0] == 'I' && cType[1] == 'E' && cType[2] == 'N' && cType[3] == 'D') {
            return (uint32_t)nextPos;
        }
        pos = nextPos;
    }
    return 0;
}

static void FitPngTo16KB(const uint8_t *srcPng, uint32_t srcLen, std::vector<uint8_t> &outPng);

static bool IsValidPngBytes(const std::vector<uint8_t> &png, size_t maxBytes);

static void DecodeXstrTitle(const uint8_t *src, uint32_t blen, wchar_t *outTitle) {
    if (!src || !outTitle || blen == 0) return;
    // Detect UTF-16BE vs UTF-8 (standard Xbox 360 XSTR is UTF-8; rare titles may use UTF-16BE)
    bool isUtf16Be = false;
    if (blen >= 2 && (blen % 2) == 0) {
        uint32_t pairs = blen / 2;
        uint32_t zeroHi = 0;
        for (uint32_t k = 0; k < pairs; ++k) {
            if (src[k * 2] == 0x00 && src[k * 2 + 1] >= 0x20 && src[k * 2 + 1] < 0x7F) zeroHi++;
        }
        if (zeroHi * 2 >= pairs && zeroHi >= 2) isUtf16Be = true;
    }
    wchar_t tmp[128];
    memset(tmp, 0, sizeof(tmp));
    int outIdx = 0;
    if (isUtf16Be) {
        int chars = (int)(blen / 2);
        if (chars > 127) chars = 127;
        for (int k = 0; k < chars; ++k) {
            uint16_t ch = RdBE16(&src[k * 2]);
            if (ch == 0) break;
            if (ch == 0x2122 || ch == 0x00AE || ch == 0x00A9) continue;
            if (ch >= 0x20 && ch < 0xD800) tmp[outIdx++] = (wchar_t)ch;
        }
    } else {
        uint32_t i = 0;
        while (i < blen && outIdx < 127) {
            uint8_t c0 = src[i++];
            if (c0 == 0) break;
            uint32_t cp = 0;
            if (c0 < 0x80) {
                cp = c0;
            } else if ((c0 & 0xE0) == 0xC0 && i < blen) {
                uint8_t c1 = src[i++];
                cp = ((uint32_t)(c0 & 0x1F) << 6) | (uint32_t)(c1 & 0x3F);
            } else if ((c0 & 0xF0) == 0xE0 && i + 1 < blen) {
                uint8_t c1 = src[i++]; uint8_t c2 = src[i++];
                cp = ((uint32_t)(c0 & 0x0F) << 12) | ((uint32_t)(c1 & 0x3F) << 6) | (uint32_t)(c2 & 0x3F);
            } else if ((c0 & 0xF8) == 0xF0 && i + 2 < blen) {
                i += 3;
                continue;
            } else {
                continue;
            }
            if (cp == 0x2122 || cp == 0x00AE || cp == 0x00A9) continue;
            if (cp == 0x2019 || cp == 0x2018) cp = '\'';
            if (cp == 0x2013 || cp == 0x2014) cp = '-';
            if (cp >= 0x20 && cp < 0xD800) tmp[outIdx++] = (wchar_t)cp;
        }
    }
    while (outIdx > 0 && tmp[outIdx - 1] == L' ') tmp[--outIdx] = 0;
    int printable = 0;
    for (int k = 0; k < outIdx; ++k) {
        if ((tmp[k] >= L'A' && tmp[k] <= L'Z') || (tmp[k] >= L'a' && tmp[k] <= L'z') || (tmp[k] >= L'0' && tmp[k] <= L'9'))
            printable++;
    }
    if (outIdx >= 2 && printable >= 2) {
        memcpy(outTitle, tmp, 128 * sizeof(wchar_t));
    }
}

static void CleanFallbackTitleToWchar(const char *fallbackTitle, wchar_t *cleanW, int &cwIdx) {
    if (!fallbackTitle || !fallbackTitle[0]) return;
    std::string fb = fallbackTitle;
    size_t slash = fb.find_last_of("\\/");
    if (slash != std::string::npos) fb = fb.substr(slash + 1);
    // URL-decode %XX if present
    std::string dec;
    dec.reserve(fb.size());
    for (size_t i = 0; i < fb.size(); ++i) {
        if (fb[i] == '%' && i + 2 < fb.size()) {
            char h1 = fb[i + 1], h2 = fb[i + 2];
            int v1 = (h1 >= '0' && h1 <= '9') ? (h1 - '0') : ((h1 >= 'A' && h1 <= 'F') ? (h1 - 'A' + 10) : ((h1 >= 'a' && h1 <= 'f') ? (h1 - 'a' + 10) : -1));
            int v2 = (h2 >= '0' && h2 <= '9') ? (h2 - '0') : ((h2 >= 'A' && h2 <= 'F') ? (h2 - 'A' + 10) : ((h2 >= 'a' && h2 <= 'f') ? (h2 - 'a' + 10) : -1));
            if (v1 >= 0 && v2 >= 0) {
                char c = (char)((v1 << 4) | v2);
                dec += (c >= 32 && c < 127) ? c : ' ';
                i += 2;
                continue;
            }
        }
        dec += fb[i];
    }
    fb = dec;
    // Strip known trailing archive/image extensions without truncating interior dots (e.g. F.E.A.R., L.A. Noire)
    for (int pass = 0; pass < 2; ++pass) {
        size_t dot = fb.find_last_of('.');
        if (dot == std::string::npos) break;
        std::string ext = fb.substr(dot);
        if (_stricmp(ext.c_str(), ".zip") == 0 || _stricmp(ext.c_str(), ".iso") == 0 ||
            _stricmp(ext.c_str(), ".7z") == 0  || _stricmp(ext.c_str(), ".rar") == 0 ||
            _stricmp(ext.c_str(), ".xex") == 0 || _stricmp(ext.c_str(), ".xbe") == 0 ||
            (ext.size() == 4 && ext[1] >= '0' && ext[1] <= '9' && ext[2] >= '0' && ext[2] <= '9' && ext[3] >= '0' && ext[3] <= '9')) {
            fb = fb.substr(0, dot);
        } else {
            break;
        }
    }
    size_t cut = fb.find_first_of("([");
    if (cut != std::string::npos) fb = fb.substr(0, cut);
    while (!fb.empty() && (fb[fb.size() - 1] == ' ' || fb[fb.size() - 1] == ',' || fb[fb.size() - 1] == '-' || fb[fb.size() - 1] == '_')) fb.resize(fb.size() - 1);
    while (!fb.empty() && fb[0] == ' ') fb.erase(fb.begin());
    if (fb.size() > 5 && _stricmp(fb.c_str() + fb.size() - 5, ", The") == 0) {
        fb = "The " + fb.substr(0, fb.size() - 5);
    } else if (fb.size() > 4 && _stricmp(fb.c_str() + fb.size() - 4, " The") == 0) {
        fb = "The " + fb.substr(0, fb.size() - 4);
    }
    for (size_t i = 0; i < 127 && i < fb.size(); ++i) cleanW[cwIdx++] = (wchar_t)(unsigned char)fb[i];
    cleanW[cwIdx] = 0;
}

static void ScanBufferForXdbfTitle(const uint8_t *tbuf, uint32_t toRead, wchar_t *outTitle, std::vector<uint8_t> *outPng = NULL) {
    for (uint32_t p = 0; p + 0x40 < toRead; p += 4) {
        if (memcmp(&tbuf[p], "XDBF", 4) != 0) continue;
        uint32_t entTblLen = RdBE32(&tbuf[p + 0x08]);
        uint32_t entCount  = RdBE32(&tbuf[p + 0x0C]);
        uint32_t freeLen   = RdBE32(&tbuf[p + 0x10]);
        if (entCount == 0 || entCount > 4096 || entTblLen > 4096 || freeLen > 4096) continue;
        uint64_t dataBase = (uint64_t)p + 0x18ULL + (uint64_t)entTblLen * 18ULL + (uint64_t)freeLen * 8ULL;
        if (dataBase >= toRead) continue;
        std::vector<uint8_t> fallbackPng;
        for (uint32_t e = 0; e < entCount; ++e) {
            uint32_t eOff = p + 0x18 + e * 18;
            if (eOff + 18 > toRead) break;
            uint16_t ns = RdBE16(&tbuf[eOff]);
            uint32_t idLo = RdBE32(&tbuf[eOff + 6]);
            uint32_t dOff = RdBE32(&tbuf[eOff + 10]);
            uint32_t dSz  = RdBE32(&tbuf[eOff + 14]);
            if (outPng && ns != 3 && dataBase + dOff + dSz <= toRead && dSz >= 16 && dSz <= 262144) {
                bool isTitleIcon = (ns == 2 && idLo == 0x8000);
                if (isTitleIcon || (outPng->empty() && fallbackPng.empty())) {
                    uint32_t ip = (uint32_t)(dataBase + dOff);
                    for (uint32_t sOff = 0; sOff + 8 <= dSz && sOff <= 64; ++sOff) {
                        if (tbuf[ip + sOff] == 0x89 && tbuf[ip + sOff + 1] == 0x50 && tbuf[ip + sOff + 2] == 0x4E && tbuf[ip + sOff + 3] == 0x47) {
                            uint32_t exLen = FindExactPngLength(&tbuf[ip + sOff], dSz - sOff);
                            if (exLen >= 16 && exLen <= dSz - sOff) {
                                std::vector<uint8_t> decoded;
                                if (exLen <= 16384 && IsValidPngBytes(std::vector<uint8_t>(&tbuf[ip + sOff], &tbuf[ip + sOff + exLen]), 16384)) {
                                    decoded.assign(&tbuf[ip + sOff], &tbuf[ip + sOff + exLen]);
                                } else {
                                    FitPngTo16KB(&tbuf[ip + sOff], exLen, decoded);
                                }
                                if (!decoded.empty()) {
                                    if (isTitleIcon) *outPng = decoded;
                                    else if (fallbackPng.empty()) fallbackPng = decoded;
                                }
                            }
                            break;
                        }
                    }
                }
            }
            if (ns == 3 && idLo == 1 && dataBase + dOff + 16 <= toRead && dSz >= 16) {
                uint32_t xp = (uint32_t)(dataBase + dOff);
                if (memcmp(&tbuf[xp], "XSTR", 4) == 0) {
                    uint16_t sc = RdBE16(&tbuf[xp + 12]);
                    uint32_t cur = xp + 14;
                    for (uint16_t s = 0; s < sc && cur + 4 <= toRead; ++s) {
                        uint16_t sid = RdBE16(&tbuf[cur]);
                        uint16_t blen = RdBE16(&tbuf[cur + 2]);
                        cur += 4;
                        if (cur + blen > toRead) break;
                        if (sid == 0x8000 && blen >= 2) {
                            DecodeXstrTitle(&tbuf[cur], blen, outTitle);
                        }
                        cur += blen;
                    }
                }
            }
        }
        if (outPng && outPng->empty() && !fallbackPng.empty()) *outPng = fallbackPng;
        if (outTitle[0] != 0 && (!outPng || !outPng->empty())) return;
    }
}

static void ScanSeekableFileForXdbfTitle(FILE *rf, long fLen, wchar_t *outTitle, std::vector<uint8_t> *outPng) {
    if (!rf || fLen < 0x40) return;
    const uint32_t CHUNK = 131072U;
    std::vector<uint8_t> wBuf(CHUNK + 64U, 0);
    for (long pos = 0; pos < fLen; pos += (long)CHUNK) {
        fseek(rf, pos, SEEK_SET);
        size_t nRead = fread(&wBuf.front(), 1, CHUNK + 64U, rf);
        if (nRead < 0x18) break;
        for (size_t p = 0; p + 0x18 <= nRead; ++p) {
            if (wBuf[p] != 'X' || wBuf[p + 1] != 'D' || wBuf[p + 2] != 'B' || wBuf[p + 3] != 'F') continue;
            long xdbfPos = pos + (long)p;
            uint32_t entTblLen = RdBE32(&wBuf[p + 0x08]);
            uint32_t entCount  = RdBE32(&wBuf[p + 0x0C]);
            uint32_t freeLen   = RdBE32(&wBuf[p + 0x10]);
            if (entCount == 0 || entCount > 4096 || entTblLen > 4096 || freeLen > 4096) continue;
            long dataBase = xdbfPos + 0x18L + (long)entTblLen * 18L + (long)freeLen * 8L;
            if (dataBase >= fLen) continue;
            std::vector<uint8_t> tbl(entCount * 18U, 0);
            fseek(rf, xdbfPos + 0x18L, SEEK_SET);
            if (fread(&tbl.front(), 1, tbl.size(), rf) != tbl.size()) continue;
            std::vector<uint8_t> fallbackPng;
            for (uint32_t e = 0; e < entCount; ++e) {
                const uint8_t *ent = &tbl[e * 18U];
                uint16_t ns   = RdBE16(ent);
                uint32_t idLo = RdBE32(ent + 6);
                uint32_t dOff = RdBE32(ent + 10);
                uint32_t dSz  = RdBE32(ent + 14);
                long entryAbs = dataBase + (long)dOff;
                if (entryAbs < dataBase || entryAbs + (long)dSz > fLen) continue;
                if (outPng && ns != 3 && dSz >= 16 && dSz <= 262144) {
                    bool isTitleIcon = (ns == 2 && idLo == 0x8000);
                    if (isTitleIcon || (outPng->empty() && fallbackPng.empty())) {
                        std::vector<uint8_t> eb(dSz, 0);
                        fseek(rf, entryAbs, SEEK_SET);
                        if (fread(&eb.front(), 1, dSz, rf) == dSz) {
                            for (uint32_t sOff = 0; sOff + 8 <= dSz && sOff <= 64; ++sOff) {
                                if (eb[sOff] == 0x89 && eb[sOff + 1] == 0x50 && eb[sOff + 2] == 0x4E && eb[sOff + 3] == 0x47) {
                                    const uint8_t *ebPtr = &eb.front() + sOff;
                                    uint32_t exLen = FindExactPngLength(ebPtr, dSz - sOff);
                                    if (exLen >= 16 && exLen <= dSz - sOff) {
                                        std::vector<uint8_t> decoded;
                                        if (exLen <= 16384 && IsValidPngBytes(std::vector<uint8_t>(ebPtr, ebPtr + exLen), 16384)) {
                                            decoded.assign(ebPtr, ebPtr + exLen);
                                        } else {
                                            FitPngTo16KB(ebPtr, exLen, decoded);
                                        }
                                        if (!decoded.empty()) {
                                            if (isTitleIcon) *outPng = decoded;
                                            else if (fallbackPng.empty()) fallbackPng = decoded;
                                        }
                                    }
                                    break;
                                }
                            }
                        }
                    }
                }
                if (outTitle && outTitle[0] == 0 && ns == 3 && idLo == 1 && dSz >= 16 && dSz <= 262144) {
                    std::vector<uint8_t> xb(dSz, 0);
                    fseek(rf, entryAbs, SEEK_SET);
                    if (fread(&xb.front(), 1, dSz, rf) == dSz && memcmp(&xb.front(), "XSTR", 4) == 0) {
                        uint16_t sc = RdBE16(&xb[12]);
                        uint32_t cur = 14;
                        for (uint16_t s = 0; s < sc && cur + 4 <= dSz; ++s) {
                            uint16_t sid = RdBE16(&xb[cur]);
                            uint16_t blen = RdBE16(&xb[cur + 2]);
                            cur += 4;
                            if (cur + blen > dSz) break;
                            if (sid == 0x8000 && blen >= 2) {
                                DecodeXstrTitle(&xb[cur], blen, outTitle);
                            }
                            cur += blen;
                        }
                    }
                }
            }
            if (outPng && outPng->empty() && !fallbackPng.empty()) *outPng = fallbackPng;
            if ((!outTitle || outTitle[0] != 0) && (!outPng || !outPng->empty())) return;
        }
    }
}

static void ScanSeekableFileForEmbeddedPng(FILE *rf, long fLen, std::vector<uint8_t> &outPng) {
    if (!rf || fLen < 64 || !outPng.empty()) return;
    const size_t PWIN = 131072U;
    std::vector<uint8_t> pbuf(PWIN + 65536U, 0);
    for (long pos = 0; pos < fLen && outPng.empty(); pos += (long)PWIN) {
        fseek(rf, pos, SEEK_SET);
        size_t nRead = fread(&pbuf.front(), 1, PWIN + 65536U, rf);
        if (nRead < 16) break;
        for (size_t p = 0; p + 16 <= nRead; ++p) {
            if (pbuf[p] == 0x89 && pbuf[p + 1] == 0x50 && pbuf[p + 2] == 0x4E && pbuf[p + 3] == 0x47 &&
                pbuf[p + 4] == 0x0D && pbuf[p + 5] == 0x0A && pbuf[p + 6] == 0x1A && pbuf[p + 7] == 0x0A) {
                const uint8_t *pPtr = &pbuf.front() + p;
                uint32_t exLen = FindExactPngLength(pPtr, (uint32_t)(nRead - p));
                if (exLen >= 64 && exLen <= 65536 && p + exLen <= nRead) {
                    std::vector<uint8_t> cand(pPtr, pPtr + exLen);
                    if (exLen <= 16384) outPng = cand;
                    else FitPngTo16KB(&cand.front(), exLen, outPng);
                    if (!outPng.empty()) break;
                }
            }
        }
    }
}

static std::string GetWritableXexTempPath() {
    if (GetFileAttributesA("Hdd1:\\") != INVALID_FILE_ATTRIBUTES) {
        return "Hdd1:\\xex_scan.tmp";
    }
    return "game:\\xex_scan.tmp";
}

static void ExtractTitleFromXexTail(DiscStream *disc, uint32_t xexSector, uint32_t xexSize, wchar_t *outTitle, std::vector<uint8_t> *outPng = NULL) {
    if (xexSize < 0x100) return;
    if (outTitle != 0 && outTitle[0] != 0 && (!outPng || !outPng->empty())) return;

    // 1. Fast scan of unencrypted tail & head (works for decrypted/dev XEXs)
    const uint32_t CHUNK = 262144U;
    std::vector<uint8_t> tbuf(CHUNK + 32768U, 0);
    uint32_t tailStart = 0U;
    for (uint32_t base = tailStart; base < xexSize; base += CHUNK) {
        uint32_t toRead = (xexSize - base) > (CHUNK + 32768U) ? (CHUNK + 32768U) : (xexSize - base);
        if (!disc->ReadBytes((uint64_t)xexSector * SECTOR_SIZE + base, &tbuf.front(), toRead)) break;
        ScanBufferForXdbfTitle(&tbuf.front(), toRead, outTitle, outPng);
        if (outTitle != 0 && outTitle[0] != 0 && (!outPng || !outPng->empty())) return;
    }

    // 2. Read XEX2 header & derive per-game AES-128 key if retail-encrypted (encType == 1)
    std::vector<uint8_t> hdrV(0x10000, 0); uint8_t *hdr = &hdrV.front();
    uint32_t hdrLen = (xexSize < 0x10000U) ? xexSize : 0x10000U;
    if (!disc->ReadBytes((uint64_t)xexSector * SECTOR_SIZE, hdr, hdrLen)) return;
    uint32_t peOff = RdBE32(&hdr[0x08]), certOff = RdBE32(&hdr[0x10]), optCount = RdBE32(&hdr[0x14]);
    uint16_t encType = 0, compType = 0;
    uint32_t winSize = 0x20000, firstBlockSz = 0;
    for (uint32_t i = 0; i < optCount && 0x18 + i * 8 + 8 <= hdrLen; ++i) {
        uint32_t id = RdBE32(&hdr[0x18 + i * 8]), val = RdBE32(&hdr[0x18 + i * 8 + 4]);
        if (id == 0x000003FF && val + 16 <= hdrLen) {
            encType = RdBE16(&hdr[val + 4]);
            compType = RdBE16(&hdr[val + 6]);
            if (compType == 2) { winSize = RdBE32(&hdr[val + 8]); firstBlockSz = RdBE32(&hdr[val + 12]); }
        }
    }
    LogPrintf("  [XEX2] peOff=0x%X enc=%u comp=%u win=0x%X blk0=%u\n", (unsigned int)peOff, (unsigned int)encType, (unsigned int)compType, (unsigned int)winSize, (unsigned int)firstBlockSz);

    XECRYPT_AES_STATE gameAes;
    BYTE aesIv[16];
    memset(aesIv, 0, sizeof(aesIv));
    bool hasAes = false;
    if (encType == 1 && certOff + 0x160 <= xexSize) {
        BYTE encKey[16], decKey[16];
        if (disc->ReadBytes((uint64_t)xexSector * SECTOR_SIZE + certOff + 0x150, encKey, 16)) {
            static const BYTE retailMasterKey[16] = { 0x20,0xB1,0x85,0xA5, 0x9D,0x28,0xFD,0xC3, 0x40,0x58,0x3F,0xBB, 0x08,0x96,0xBF,0x91 };
            XECRYPT_AES_STATE masterAes;
            XeCryptAesKey(&masterAes, retailMasterKey);
            XeCryptAesEcb(&masterAes, encKey, decKey, FALSE);
            XeCryptAesKey(&gameAes, decKey);
            hasAes = true;
        }
    }

    // 3. Normal LZX compressed XEX2 (compType == 2): decrypt each block with AES-128-CBC, then LZX decompress
    if (compType == 2 && firstBlockSz > 24 && peOff < xexSize) {
        if (winSize < 0x8000U || winSize > 0x200000U || (winSize & (winSize - 1U)) != 0) winSize = 0x20000U;
        XMEMCODEC_PARAMETERS_LZX lzxP = { 0, winSize, 0 };
        XMEMDECOMPRESSION_CONTEXT ctx = NULL;
        std::string tmpPath = GetWritableXexTempPath();
        remove(tmpPath.c_str());
        if (SUCCEEDED(XMemCreateDecompressionContext(XMEMCODEC_LZX, &lzxP, XMEMCOMPRESS_STREAM, &ctx)) && ctx) {
            uint64_t curOff = (uint64_t)xexSector * SECTOR_SIZE + peOff;
            uint32_t blkSz = firstBlockSz;
            std::vector<uint8_t> compBuf, decBuf(131072);
            ScanBufferForXdbfTitle(hdr, hdrLen, outTitle, outPng);
            FILE *tf = fopen(tmpPath.c_str(), "wb");
            uint32_t blocksDone = 0;
            uint64_t totalDecomp = 0;
            HRESULT lastHr = S_OK;
            const uint64_t MAX_DECOMP_BYTES = 32ULL * 1024ULL * 1024ULL;
            while (blkSz > 24 && blkSz < 4 * 1024 * 1024 && blocksDone < 2048 && totalDecomp < MAX_DECOMP_BYTES && curOff + blkSz <= (uint64_t)xexSector * SECTOR_SIZE + xexSize) {
                compBuf.resize(blkSz);
                if (!disc->ReadBytes(curOff, &compBuf.front(), blkSz)) break;
                if (hasAes) XeCryptAesCbc(&gameAes, &compBuf.front(), (DWORD)(blkSz & ~15U), &compBuf.front(), aesIv, FALSE);
                uint32_t nextBlk = RdBE32(&compBuf.front());
                const uint8_t *srcStart = &compBuf.front() + 24;
                const uint8_t *srcEnd = &compBuf.front() + blkSz;
                // Walk 2-byte BE sub-chunk framing to find the exact end before 0x0000 + AES padding
                const uint8_t *walk = srcStart;
                while (walk + 2 <= srcEnd) {
                    uint16_t subLen = RdBE16(walk);
                    if (subLen == 0) break;
                    if (walk + 2 + subLen > srcEnd) { walk = srcEnd; break; }
                    walk += 2 + subLen;
                }
                const uint8_t *srcPtr = srcStart;
                SIZE_T srcRem = (SIZE_T)(walk - srcStart);
                bool streamErr = false;
                while (srcRem > 0 && totalDecomp < MAX_DECOMP_BYTES) {
                    SIZE_T dstLen = decBuf.size(), srcUsed = srcRem;
                    HRESULT hr = XMemDecompressStream(ctx, &decBuf.front(), &dstLen, srcPtr, &srcUsed);
                    lastHr = hr;
                    if (dstLen > decBuf.size()) dstLen = decBuf.size();
                    if (dstLen > 0 && tf) {
                        fwrite(&decBuf.front(), 1, dstLen, tf);
                        totalDecomp += (uint64_t)dstLen;
                    }
                    if (srcUsed > srcRem) { streamErr = true; break; }
                    srcPtr += srcUsed; srcRem -= srcUsed;
                    if (hr == XMCDERR_MOREDATA) {
                        if (srcUsed == 0 && dstLen == 0) break;
                        continue;
                    }
                    if (FAILED(hr) || (srcUsed == 0 && dstLen == 0)) { streamErr = true; break; }
                }
                blocksDone++;
                if (streamErr || nextBlk == 0) break;
                curOff += blkSz; blkSz = nextBlk;
            }
            if (tf) fclose(tf);
            XMemDestroyDecompressionContext(ctx);
            FILE *rf = fopen(tmpPath.c_str(), "rb");
            if (rf) {
                fseek(rf, 0, SEEK_END); long fLen = ftell(rf); fseek(rf, 0, SEEK_SET);
                uint8_t peMagic[4] = {0,0,0,0};
                if (fLen >= 4) { fread(peMagic, 1, 4, rf); fseek(rf, 0, SEEK_SET); }
                LogPrintf("  [XEX2] LZX decompressed %ld bytes (%u blks, hr=0x%08X, magic=%02X%02X%02X%02X) -> scanning XDBF\n",
                          fLen, (unsigned int)blocksDone, (unsigned int)lastHr,
                          peMagic[0], peMagic[1], peMagic[2], peMagic[3]);
                ScanSeekableFileForXdbfTitle(rf, fLen, outTitle, outPng);
                LogPrintf("  [XEX2] XDBF scan done (png=%u)\n", outPng ? (unsigned int)outPng->size() : 0U);
                if (outPng && outPng->empty()) {
                    ScanSeekableFileForEmbeddedPng(rf, fLen, *outPng);
                    LogPrintf("  [XEX2] EmbPNG scan done (png=%u)\n", (unsigned int)outPng->size());
                }
                fclose(rf);
            }
            remove(tmpPath.c_str());
            if (outTitle != 0 && outTitle[0] != 0 && (!outPng || !outPng->empty())) return;
        }
    }

    // 4. Basic / Uncompressed XEX2 (compType == 1): decrypt full PE payload to temp file & scan seekably
    // (fixes large XDBF tables > 256KB where sliding-window dataBase+dOff+dSz exceeded chunk bounds!)
    if (compType != 2 && peOff < xexSize) {
        std::string tmpPath = GetWritableXexTempPath();
        remove(tmpPath.c_str());
        FILE *tf = fopen(tmpPath.c_str(), "wb");
        std::vector<uint8_t> peBuf(CHUNK, 0);
        uint64_t writtenPe = 0;
        const uint64_t MAX_PE_SCAN = 32ULL * 1024ULL * 1024ULL;
        for (uint32_t off = peOff; off + 16 <= xexSize && writtenPe < MAX_PE_SCAN; off += CHUNK) {
            uint32_t toRead = (xexSize - off) > CHUNK ? CHUNK : (xexSize - off);
            uint32_t aligned = toRead & ~15U;
            if (aligned == 0) break;
            if (!disc->ReadBytes((uint64_t)xexSector * SECTOR_SIZE + off, &peBuf.front(), aligned)) break;
            if (hasAes) XeCryptAesCbc(&gameAes, &peBuf.front(), (DWORD)aligned, &peBuf.front(), aesIv, FALSE);
            if (tf) {
                fwrite(&peBuf.front(), 1, aligned, tf);
                writtenPe += (uint64_t)aligned;
            }
        }
        if (tf) fclose(tf);
        FILE *rf = fopen(tmpPath.c_str(), "rb");
        if (rf) {
            fseek(rf, 0, SEEK_END); long fLen = ftell(rf); fseek(rf, 0, SEEK_SET);
            ScanSeekableFileForXdbfTitle(rf, fLen, outTitle, outPng);
            if (outPng && outPng->empty()) ScanSeekableFileForEmbeddedPng(rf, fLen, *outPng);
            fclose(rf);
        }
        remove(tmpPath.c_str());
    }
}

static std::string ToLowerAscii(const std::string &s) {
    std::string r = s;
    for (size_t i = 0; i < r.size(); ++i) if (r[i] >= 'A' && r[i] <= 'Z') r[i] = (char)(r[i] - 'A' + 'a');
    return r;
}

static bool IsMinorTitleWord(const std::string &w) {
    std::string lw = ToLowerAscii(w);
    return (lw == "a" || lw == "an" || lw == "the" || lw == "and" || lw == "or" || lw == "of" ||
            lw == "in" || lw == "on" || lw == "at" || lw == "to" || lw == "for" || lw == "with" || lw == "by");
}

static std::string ExpandKnownTitle(const std::string &rawIn) {
    std::string s = rawIn;
    size_t tnPos = s.find("TitleName=");
    if (tnPos == std::string::npos) {
        std::string ls = ToLowerAscii(s);
        size_t ltn = ls.find("titlename=");
        if (ltn != std::string::npos) tnPos = ltn;
    }
    if (tnPos != std::string::npos) {
        s = s.substr(tnPos + 10);
        size_t br = s.find('[');
        if (br != std::string::npos) s = s.substr(0, br);
    }
    while (!s.empty() && (s[0] == ' ' || s[0] == '\t' || s[0] == '[' || s[0] == ']')) s.erase(s.begin());
    while (!s.empty() && (s[s.size() - 1] == ' ' || s[s.size() - 1] == '\t')) s.resize(s.size() - 1);

    // Strip trademark / copyright tokens
    const char *badToks[] = { "(TM)", "(tm)", "(R)", "(r)", "(C)", "(c)" };
    for (int i = 0; i < 6; ++i) {
        size_t p = 0;
        while ((p = s.find(badToks[i], p)) != std::string::npos) s.erase(p, strlen(badToks[i]));
    }

    // Specific expansions / truncation repairs for fullest titles
    std::string ls = ToLowerAscii(s);
    if (ls.find("x-men origins") != std::string::npos && ls.find("uncaged edi") != std::string::npos && ls.find("edition") == std::string::npos) {
        return "X-Men Origins: Wolverine - Uncaged Edition";
    }
    if (ls == "ff13" || ls == "final fantasy 13" || ls == "final fantasy xiii") return "Final Fantasy XIII";
    if (ls == "lok" || ls == "legacy of kain") return "Legacy of Kain: Defiance";
    if (ls == "twoc" || ls.find("wrath of cortex") != std::string::npos) return "Crash Bandicoot: The Wrath of Cortex";
    if (ls == "blinx 2" || ls == "blinx2" || ls.find("blinx 2:") != std::string::npos) return "Blinx 2: Masters of Time and Space";
    if (ls == "nier") return "NieR Replicant ver.1.22474487139...";
    if (ls.find("soulcaliber") != std::string::npos || ls.find("soul calibur") != std::string::npos || ls == "sc2") return "Soulcalibur II";

    // Title-case word pass
    std::string out;
    size_t i = 0;
    bool atStart = true;
    bool afterBreak = true;
    while (i < s.size()) {
        if (s[i] == ' ' || s[i] == '\t') {
            if (!out.empty() && out[out.size() - 1] != ' ') out += ' ';
            ++i;
            continue;
        }
        if (s[i] == ':' || s[i] == '-') {
            if (!out.empty() && out[out.size() - 1] == ' ' && s[i] == ':') out.resize(out.size() - 1);
            out += s[i];
            afterBreak = true;
            atStart = false;
            ++i;
            continue;
        }
        size_t j = i;
        while (j < s.size() && s[j] != ' ' && s[j] != '\t' && s[j] != ':' && s[j] != '-') ++j;
        std::string tok = s.substr(i, j - i);
        std::string ltok = ToLowerAscii(tok);
        std::string normTok;
        if (ltok == "007" || ltok == "ii" || ltok == "iii" || ltok == "iv" || ltok == "vi" || ltok == "vii" || ltok == "viii" || ltok == "xiii") {
            for (size_t k = 0; k < tok.size(); ++k) normTok += (char)((tok[k] >= 'a' && tok[k] <= 'z') ? (tok[k] - 'a' + 'A') : tok[k]);
        } else if (ltok == "lego") {
            normTok = "LEGO";
        } else if (ltok == "bioshock") {
            normTok = "BioShock";
        } else if (ltok == "nightfire") {
            normTok = "NightFire";
        } else if (!atStart && !afterBreak && IsMinorTitleWord(tok)) {
            normTok = ltok;
        } else {
            for (size_t k = 0; k < tok.size(); ++k) {
                char ch = tok[k];
                if (k == 0) normTok += (char)((ch >= 'a' && ch <= 'z') ? (ch - 'a' + 'A') : ch);
                else normTok += (char)((ch >= 'A' && ch <= 'Z') ? (ch - 'A' + 'a') : ch);
            }
        }
        if (!out.empty() && out[out.size() - 1] != ' ' && out[out.size() - 1] != '-') out += ' ';
        out += normTok;
        atStart = false;
        afterBreak = false;
        i = j;
    }
    while (!out.empty() && out[out.size() - 1] == ' ') out.resize(out.size() - 1);
    return out.empty() ? "Xbox Game" : out;
}

static void ApplyNormalizedTitleToWchar(const std::string &src, wchar_t *dstW, size_t maxChars) {
    std::string exp = ExpandKnownTitle(src);
    size_t maxLen = (maxChars > 0) ? (maxChars - 1) : 0; size_t n = (exp.size() < maxLen) ? exp.size() : maxLen;
    for (size_t i = 0; i < n; ++i) dstW[i] = (wchar_t)(unsigned char)exp[i];
    dstW[n] = 0;
}

static bool IsValidTitleCandidate(const wchar_t *wtitle) {
    if (!wtitle || !wtitle[0]) return false;
    std::string ascii;
    for (int k = 0; k < 127 && wtitle[k]; ++k) {
        uint16_t c = (uint16_t)wtitle[k];
        if (c < 0x20 || c > 0x7E) return false;
        ascii += (char)c;
    }
    while (!ascii.empty() && (ascii[0] == ' ' || ascii[0] == '\t')) ascii.erase(ascii.begin());
    if (ascii.size() < 2) return false;
    if (_strnicmp(ascii.c_str(), "Xbox_Game", 9) == 0) return false;
    if (_stricmp(ascii.c_str(), "Unknown Game") == 0) return false;
    // TitleName= strings are extracted and normalized into full titles
    return true;
}

static bool IsValidPngBytes(const std::vector<uint8_t> &png, size_t maxBytes) {
    if (png.size() < 16 || png.size() > maxBytes) return false;
    return (png[0] == 0x89 && png[1] == 0x50 && png[2] == 0x4E && png[3] == 0x47);
}

static bool ParseXexMetadata(DiscStream *disc, uint32_t sec, uint32_t sz, GameMeta &meta) {
    if (sz < 0x100) return false;
    size_t hdrRead = std::min<uint32_t>(sz, 524288);
    std::vector<uint8_t> buf(hdrRead);
    if (!disc->ReadBytes((uint64_t)sec * SECTOR_SIZE, &buf.front(), hdrRead) || memcmp(&buf.front(), "XEX2", 4) != 0) return false;

    uint64_t certOff = RdBE32(&buf[0x10]);
    uint32_t optCount = RdBE32(&buf[0x14]);
    if (certOff + 0x180ULL <= (uint64_t)hdrRead) memcpy(meta.mediaId, &buf[(size_t)certOff + 0x154], 16);

    for (uint32_t i = 0; i < optCount && (uint64_t)0x18 + (uint64_t)i * 8ULL + 8ULL <= (uint64_t)hdrRead; ++i) {
        uint32_t id = RdBE32(&buf[0x18 + i * 8]);
        uint64_t val = RdBE32(&buf[0x18 + i * 8 + 4]);
        if (id == 0x00040006 && val + 0x18ULL <= (uint64_t)hdrRead) {
            memcpy(meta.mediaId, &buf[(size_t)val], 4);
            meta.titleId = RdBE32(&buf[(size_t)val + 0x0C]);
            meta.platform = buf[(size_t)val + 0x10];
            meta.execType = buf[(size_t)val + 0x11];
            meta.discNum = buf[(size_t)val + 0x12];
            meta.totalDiscs = buf[(size_t)val + 0x13];
        }
    }
    ExtractTitleFromXexTail(disc, sec, sz, meta.titleName, &meta.pngIcon);
    if (meta.discNum == 0) meta.discNum = 1;
    if (meta.totalDiscs == 0) meta.totalDiscs = 1;
    return meta.titleId != 0;
}

static uint32_t XbeVaToFileOff(const uint8_t *shBuf, uint32_t numSecs, uint32_t baseAddr, uint32_t va, uint32_t xbeSize) {
    for (uint32_t i = 0; i < numSecs; ++i) {
        const uint8_t *sh = &shBuf[i * 0x38];
        uint32_t vAddr = Swap32(*(const uint32_t *)&sh[0x04]);
        uint32_t vSize = Swap32(*(const uint32_t *)&sh[0x08]);
        uint32_t rAddr = Swap32(*(const uint32_t *)&sh[0x0C]);
        if (va >= vAddr && va < vAddr + vSize) {
            uint32_t off = rAddr + (va - vAddr);
            if (off < xbeSize) return off;
        }
    }
    if (va >= baseAddr && (va - baseAddr) < xbeSize) return va - baseAddr;
    return 0xFFFFFFFFU;
}

static bool ExtractImageFromXbxOrBuffer(const uint8_t *buf, uint32_t len, std::vector<uint8_t> &outPng);

static void ExtractXbeXtimagePng(DiscStream *disc, uint32_t sec, uint32_t sz, const uint8_t *hdr, uint32_t baseAddr, std::vector<uint8_t> &outPng) {
    uint32_t numSecs = Swap32(*(uint32_t *)&hdr[0x11C]);
    uint32_t secHdrAddr = Swap32(*(uint32_t *)&hdr[0x120]);
    if (numSecs == 0 || numSecs > 128 || secHdrAddr < baseAddr) return;
    uint32_t secOff = secHdrAddr - baseAddr;
    if ((uint64_t)secOff + (uint64_t)numSecs * 0x38ULL > sz) return;
    std::vector<uint8_t> shBuf(numSecs * 0x38);
    if (!disc->ReadBytes((uint64_t)sec * SECTOR_SIZE + secOff, &shBuf.front(), shBuf.size())) return;
    for (uint32_t i = 0; i < numSecs; ++i) {
        const uint8_t *sh = &shBuf[i * 0x38];
        uint32_t rawAddr = Swap32(*(uint32_t *)&sh[0x0C]);
        uint32_t rawSize = Swap32(*(uint32_t *)&sh[0x10]);
        uint32_t nameAddr = Swap32(*(uint32_t *)&sh[0x14]);
        uint32_t nameOff = XbeVaToFileOff(&shBuf.front(), numSecs, baseAddr, nameAddr, sz);
        if (nameOff == 0xFFFFFFFFU || nameOff + 10 > sz) continue;
        std::vector<char> snameV(16, 0); char *sname = &snameV.front();
        if (!disc->ReadBytes((uint64_t)sec * SECTOR_SIZE + nameOff, sname, 10)) continue;
        if (strcmp(sname, "$$XTIMAGE") != 0 && strcmp(sname, "$$XSIMAGE") != 0) continue;
        LogPrintf("  [XBE] Found %s rawAddr=0x%X rawSize=%u\n", sname, (unsigned int)rawAddr, (unsigned int)rawSize);
        if (rawSize < 0x30 || rawSize > 1048576 || (uint64_t)rawAddr + rawSize > sz) continue;
        std::vector<uint8_t> xpr(rawSize);
        if (!disc->ReadBytes((uint64_t)sec * SECTOR_SIZE + rawAddr, &xpr.front(), rawSize)) continue;
        if (memcmp(&xpr.front(), "XPR0", 4) == 0) {
            std::vector<uint8_t> xprPng;
            if (ExtractImageFromXbxOrBuffer(&xpr.front(), rawSize, xprPng) && IsValidPngBytes(xprPng, 65536)) {
                if (xprPng.size() <= 16384) outPng.swap(xprPng);
                else FitPngTo16KB(&xprPng.front(), (uint32_t)xprPng.size(), outPng);
                if (!outPng.empty()) return;
            }
        }
        uint32_t dataStart = 0;
        if (memcmp(&xpr.front(), "XPR0", 4) == 0) {
            dataStart = Swap32(*(uint32_t *)(&xpr.front() + 8));
        } else if (rawSize != 8192 && rawSize != 2048 && rawSize != 16384 && rawSize != 4096 && rawSize != 65536) {
            continue;
        }
        if (dataStart >= rawSize) continue;
        uint32_t dxtBytes = rawSize - dataStart;
        UINT dim = 0; int mode = 1; // 1=DXT1, 2=ARGB32, 3=DXT3/5, 4=A4R4G4B4
        if (dxtBytes >= 65536 && dxtBytes < 262144 && (dxtBytes % (128 * 128 * 4)) == 0) { dim = 128; mode = 2; }
        else if (dxtBytes == 32768) { dim = 128; mode = 4; }
        else if (dxtBytes >= 16384 && dxtBytes < 65536 && (dxtBytes % 16) == 0) { dim = 128; mode = 3; }
        else if (dxtBytes >= 8192 && dxtBytes < 16384 && (dxtBytes % 8) == 0) { dim = 128; mode = 1; }
        else if (dxtBytes >= 4096 && dxtBytes < 8192 && (dxtBytes % 16) == 0) { dim = 64; mode = 3; }
        else if (dxtBytes >= 2048 && dxtBytes < 4096 && (dxtBytes % 8) == 0) { dim = 64; mode = 1; }
        if (dim == 0) {
            if (dxtBytes >= 8192) { dim = 128; mode = 1; }
            else if (dxtBytes >= 2048) { dim = 64; mode = 1; }
            else continue;
        }

        UINT argbBytes = dim * dim * 4;
        void *physMem = XPhysicalAlloc(argbBytes, MAXULONG_PTR, 128, PAGE_READWRITE);
        if (!physMem) continue;
        uint32_t *dstPixels = (uint32_t *)physMem;
        memset(dstPixels, 0, argbBytes);
        const uint8_t *src = &xpr[dataStart];
        if (mode == 2) {
            for (UINT pIdx = 0; pIdx < dim * dim && (pIdx * 4 + 3) < dxtBytes; ++pIdx) {
                dstPixels[pIdx] = ((uint32_t)src[pIdx*4+3] << 24) | ((uint32_t)src[pIdx*4+2] << 16) | ((uint32_t)src[pIdx*4+1] << 8) | (uint32_t)src[pIdx*4+0];
            }
        } else if (mode == 4) {
            for (UINT pIdx = 0; pIdx < dim * dim && (pIdx * 2 + 1) < dxtBytes; ++pIdx) {
                uint16_t v = (uint16_t)src[pIdx*2] | ((uint16_t)src[pIdx*2+1] << 8);
                uint32_t a = ((v >> 12) & 0xFU) * 17U;
                uint32_t r = ((v >> 8) & 0xFU) * 17U;
                uint32_t g = ((v >> 4) & 0xFU) * 17U;
                uint32_t b = (v & 0xFU) * 17U;
                dstPixels[pIdx] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        } else {
            UINT blkStride = (mode == 3) ? 16 : 8;
            UINT bw = dim / 4, bh = dim / 4;
            for (UINT by = 0; by < bh; ++by) {
                for (UINT bx = 0; bx < bw; ++bx) {
                    UINT bIdx = by * bw + bx;
                    if ((bIdx + 1) * blkStride > dxtBytes) break;
                    const uint8_t *blk = src + bIdx * blkStride + ((mode == 3) ? 8 : 0);
                    uint16_t c0 = (uint16_t)blk[0] | ((uint16_t)blk[1] << 8);
                    uint16_t c1 = (uint16_t)blk[2] | ((uint16_t)blk[3] << 8);
                    uint32_t bits = (uint32_t)blk[4] | ((uint32_t)blk[5] << 8) | ((uint32_t)blk[6] << 16) | ((uint32_t)blk[7] << 24);
                    std::vector<uint32_t> pal(4, 0);
                    uint32_t r0 = ((c0 >> 11) & 0x1F) * 255 / 31;
                    uint32_t g0 = ((c0 >> 5) & 0x3F) * 255 / 63;
                    uint32_t b0 = (c0 & 0x1F) * 255 / 31;
                    uint32_t r1 = ((c1 >> 11) & 0x1F) * 255 / 31;
                    uint32_t g1 = ((c1 >> 5) & 0x3F) * 255 / 63;
                    uint32_t b1 = (c1 & 0x1F) * 255 / 31;
                    pal[0] = 0xFF000000U | (r0 << 16) | (g0 << 8) | b0;
                    pal[1] = 0xFF000000U | (r1 << 16) | (g1 << 8) | b1;
                    if (c0 > c1) {
                        pal[2] = 0xFF000000U | (((2 * r0 + r1) / 3) << 16) | (((2 * g0 + g1) / 3) << 8) | ((2 * b0 + b1) / 3);
                        pal[3] = 0xFF000000U | (((r0 + 2 * r1) / 3) << 16) | (((g0 + 2 * g1) / 3) << 8) | ((b0 + 2 * b1) / 3);
                    } else {
                        pal[2] = 0xFF000000U | (((r0 + r1) / 2) << 16) | (((g0 + g1) / 2) << 8) | ((b0 + b1) / 2);
                        pal[3] = 0x00000000U;
                    }
                    for (UINT py = 0; py < 4; ++py) {
                        for (UINT px = 0; px < 4; ++px) {
                            uint32_t code = (bits >> ((py * 4 + px) * 2)) & 3U;
                            dstPixels[(by * 4 + py) * dim + (bx * 4 + px)] = pal[code];
                        }
                    }
                }
            }
        }

        IDirect3DTexture9 tex;
        XGSetTextureHeader(dim, dim, 1, 0, D3DFMT_LIN_A8R8G8B8, 0, 0, XGHEADER_CONTIGUOUS_MIP_OFFSET, 0, &tex, NULL, NULL);
        XGOffsetResourceAddress(&tex, physMem);
        IDirect3DSurface9 *pSurf = NULL;
        if (SUCCEEDED(tex.GetSurfaceLevel(0, &pSurf)) && pSurf) {
            ID3DXBuffer *pPng = NULL;
            if (SUCCEEDED(D3DXSaveSurfaceToFileInMemory(&pPng, D3DXIFF_PNG, pSurf, NULL, NULL)) && pPng) {
                DWORD pSz = pPng->GetBufferSize();
                if (pSz > 8 && pSz <= 262144) {
                    const uint8_t *pPtr = (const uint8_t *)pPng->GetBufferPointer();
                    if (pSz <= 16384) {
                        outPng.assign(pPtr, pPtr + pSz);
                    } else {
                        FitPngTo16KB(pPtr, (uint32_t)pSz, outPng);
                    }
                }
                pPng->Release();
            }
            pSurf->Release();
        }
        XPhysicalFree(physMem);
        if (!outPng.empty()) return;
    }
    if (outPng.empty()) {
        const uint32_t XBE_CHUNK = 262144U;
        std::vector<uint8_t> xbuf(XBE_CHUNK + 32768U, 0);
        for (uint32_t off = 0; off < sz && outPng.empty(); off += XBE_CHUNK) {
            uint32_t toRead = ((sz - off) > (XBE_CHUNK + 32768U)) ? (XBE_CHUNK + 32768U) : (sz - off);
            if (!disc->ReadBytes((uint64_t)sec * SECTOR_SIZE + off, &xbuf.front(), toRead)) break;
            for (uint32_t p = 0; p + 16 <= toRead; ++p) {
                if (xbuf[p] == 0x89 && xbuf[p + 1] == 0x50 && xbuf[p + 2] == 0x4E && xbuf[p + 3] == 0x47) {
                    FitPngTo16KB(&xbuf[p], toRead - p, outPng);
                    if (!outPng.empty()) break;
                }
            }
        }
    }
}
static bool ParseXbeMetadata(DiscStream *disc, uint32_t sec, uint32_t sz, GameMeta &meta) {
    if (sz < 0x200) return false;
    uint8_t hdr[0x200];
    if (!disc->ReadBytes((uint64_t)sec * SECTOR_SIZE, hdr, sizeof(hdr)) || memcmp(hdr, "XBEH", 4) != 0) return false;

    uint32_t baseAddr = Swap32(*(uint32_t *)&hdr[0x104]);
    uint32_t certAddr = Swap32(*(uint32_t *)&hdr[0x118]);
    if (certAddr < baseAddr) return false;
    uint8_t cert[0x100];
    if (!disc->ReadBytes((uint64_t)sec * SECTOR_SIZE + (certAddr - baseAddr), cert, sizeof(cert))) return false;

    meta.titleId = Swap32(*(uint32_t *)&cert[0x08]);
    for (int i = 0; i < 40; ++i) {
        uint16_t ch = Swap16(*(uint16_t *)&cert[0x0C + i * 2]);
        meta.titleName[i] = (wchar_t)ch;
        if (ch == 0) break;
    }
    memset(meta.mediaId, 0, 16);
    *(uint32_t *)meta.mediaId = Swap32(meta.titleId);
    ExtractXbeXtimagePng(disc, sec, sz, hdr, baseAddr, meta.pngIcon);
    meta.discNum = 1; meta.totalDiscs = 1; meta.platform = 1; meta.execType = 1;
    return meta.titleId != 0;
}

static void WriteBE32(uint8_t *dst, uint32_t val) {
    *(dst + 0) = (uint8_t)(val >> 24);
    *(dst + 1) = (uint8_t)(val >> 16);
    *(dst + 2) = (uint8_t)(val >> 8);
    *(dst + 3) = (uint8_t)val;
}
static void WriteBE64(uint8_t *dst, uint64_t val) {
    WriteBE32(dst, (uint32_t)(val >> 32));
    WriteBE32(dst + 4, (uint32_t)val);
}

static uint64_t ComputeUsedXisoBytes(DiscStream *disc, uint32_t rootSector, uint32_t rootSize, uint64_t maxBytes) {
    uint64_t maxEnd = ((uint64_t)rootSector * SECTOR_SIZE) + rootSize;
    std::vector<std::pair<uint32_t, uint32_t> > q;
    q.push_back(std::make_pair(rootSector, rootSize));
    for (size_t idx = 0; idx < q.size() && idx < 4096; ++idx) {
        std::vector<XisoDirEntry> ents;
        if (!ListXisoDirectory(disc, q[idx].first, q[idx].second, ents)) continue;
        for (size_t i = 0; i < ents.size(); ++i) {
            uint64_t endByte = ((uint64_t)ents[i].sector * SECTOR_SIZE) + ents[i].size;
            if (endByte > maxEnd) maxEnd = endByte;
            if (ents[i].isDir && ents[i].size > 0) {
                q.push_back(std::make_pair(ents[i].sector, ents[i].size));
            }
        }
    }
    maxEnd = (maxEnd + BLOCK_SIZE - 1) & ~(BLOCK_SIZE - 1);
    return (maxEnd > 0 && maxEnd < maxBytes) ? maxEnd : maxBytes;
}

static void EncodeBgra64ToPng(const uint8_t *bgra64, std::vector<uint8_t> &outPng) {
    if (!bgra64) return;
    void *physMem = XPhysicalAlloc(64 * 64 * 4, MAXULONG_PTR, 128, PAGE_READWRITE);
    if (!physMem) return;
    uint32_t *dst = (uint32_t *)physMem;
    for (int i = 0; i < 64 * 64; ++i) {
        uint32_t b = bgra64[i * 4 + 0], g = bgra64[i * 4 + 1], r = bgra64[i * 4 + 2], a = bgra64[i * 4 + 3];
        dst[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
    IDirect3DTexture9 tex;
    XGSetTextureHeader(64, 64, 1, 0, D3DFMT_LIN_A8R8G8B8, 0, 0, XGHEADER_CONTIGUOUS_MIP_OFFSET, 0, &tex, NULL, NULL);
    XGOffsetResourceAddress(&tex, physMem);
    IDirect3DSurface9 *pSurf = NULL;
    if (SUCCEEDED(tex.GetSurfaceLevel(0, &pSurf)) && pSurf) {
        ID3DXBuffer *pPng = NULL;
        if (SUCCEEDED(D3DXSaveSurfaceToFileInMemory(&pPng, D3DXIFF_PNG, pSurf, NULL, NULL)) && pPng) {
            DWORD pSz = pPng->GetBufferSize();
            if (pSz > 16 && pSz <= 16384) {
                const uint8_t *pPtr = (const uint8_t *)pPng->GetBufferPointer();
                outPng.assign(pPtr, pPtr + pSz);
            }
            pPng->Release();
        }
        pSurf->Release();
    }
    XPhysicalFree(physMem);
}

static void FitPngTo16KB(const uint8_t *srcPng, uint32_t srcLen, std::vector<uint8_t> &outPng) {
    outPng.clear();
    if (!srcPng || srcLen < 16) return;
    uint32_t exactLen = FindExactPngLength(srcPng, srcLen);
    if (exactLen >= 16 && exactLen <= 16384 && IsValidPngBytes(std::vector<uint8_t>(srcPng, srcPng + exactLen), 16384)) {
        outPng.assign(srcPng, srcPng + exactLen);
        return;
    }
    IDirect3DDevice9 *pDev = g_pSharedD3DDevice;
    if (pDev) {
        IDirect3DTexture9 *pSrcTex = NULL;
        HRESULT hrSrc = D3DXCreateTextureFromFileInMemoryEx(
            pDev, srcPng, srcLen,
            D3DX_DEFAULT_NONPOW2, D3DX_DEFAULT_NONPOW2, 1,
            0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
            D3DX_DEFAULT, D3DX_DEFAULT, 0, NULL, NULL, &pSrcTex
        );
        if (FAILED(hrSrc) || !pSrcTex) {
            hrSrc = D3DXCreateTextureFromFileInMemory(pDev, srcPng, srcLen, &pSrcTex);
        }
        if (SUCCEEDED(hrSrc) && pSrcTex) {
            IDirect3DSurface9 *sSurf = NULL;
            if (SUCCEEDED(pSrcTex->GetSurfaceLevel(0, &sSurf)) && sSurf) {
                const UINT dims[3] = { 64, 48, 32 };
                for (int di = 0; di < 3 && outPng.empty(); ++di) {
                    UINT d = dims[di];
                    IDirect3DTexture9 *pDstTex = NULL;
                    if (SUCCEEDED(pDev->CreateTexture(d, d, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &pDstTex, NULL)) && pDstTex) {
                        IDirect3DSurface9 *dSurf = NULL;
                        if (SUCCEEDED(pDstTex->GetSurfaceLevel(0, &dSurf)) && dSurf) {
                            if (SUCCEEDED(D3DXLoadSurfaceFromSurface(dSurf, NULL, NULL, sSurf, NULL, NULL, D3DX_FILTER_LINEAR, 0))) {
                                ID3DXBuffer *pBuf = NULL;
                                if (SUCCEEDED(D3DXSaveSurfaceToFileInMemory(&pBuf, D3DXIFF_PNG, dSurf, NULL, NULL)) && pBuf) {
                                    DWORD bSz = pBuf->GetBufferSize();
                                    const uint8_t *bPtr = (const uint8_t *)pBuf->GetBufferPointer();
                                    if (bSz >= 16 && bSz <= 16384 && bPtr) {
                                        outPng.assign(bPtr, bPtr + bSz);
                                    }
                                    pBuf->Release();
                                }
                            }
                            dSurf->Release();
                        }
                        pDstTex->Release();
                    }
                }
                sSurf->Release();
            }
            pSrcTex->Release();
        }
    }
}

static void DecodeDds64ToPng(DiscStream *disc, uint32_t ddsSec, uint32_t ddsSz, std::vector<uint8_t> &outPng) {
    if (ddsSz < 128 + 2048) return;
    uint8_t hdr[128];
    if (!disc->ReadBytes((uint64_t)ddsSec * SECTOR_SIZE, hdr, 128) || memcmp(hdr, "DDS ", 4) != 0) return;
    uint32_t h = Swap32(*(uint32_t *)&hdr[12]);
    uint32_t w = Swap32(*(uint32_t *)&hdr[16]);
    uint32_t pfFlags = Swap32(*(uint32_t *)&hdr[80]);
    uint32_t fourCC = *(uint32_t *)&hdr[84];
    uint32_t rgbBits = Swap32(*(uint32_t *)&hdr[88]);
    uint64_t off = 128;
    uint32_t cw = w, ch = h;
    while (cw >= 64 && ch >= 64) {
        uint32_t mipBytes = 0;
        if ((pfFlags & 0x40) && rgbBits == 32) mipBytes = cw * ch * 4;
        else if ((pfFlags & 0x04) && memcmp(&fourCC, "DXT1", 4) == 0) mipBytes = (cw / 4) * (ch / 4) * 8;
        else if ((pfFlags & 0x04) && (memcmp(&fourCC, "DXT3", 4) == 0 || memcmp(&fourCC, "DXT5", 4) == 0)) mipBytes = (cw / 4) * (ch / 4) * 16;
        else return;
        if (cw == 64 && ch == 64 && off + mipBytes <= ddsSz) {
            if ((pfFlags & 0x40) && rgbBits == 32) {
                std::vector<uint8_t> bgra(16384);
                if (disc->ReadBytes((uint64_t)ddsSec * SECTOR_SIZE + off, &bgra.front(), 16384))
                    EncodeBgra64ToPng(&bgra.front(), outPng);
            } else {
                bool isDxt1 = (memcmp(&fourCC, "DXT1", 4) == 0);
                uint32_t blkStride = isDxt1 ? 8 : 16;
                std::vector<uint8_t> dxt(mipBytes), bgra(16384, 0);
                if (disc->ReadBytes((uint64_t)ddsSec * SECTOR_SIZE + off, &dxt.front(), mipBytes)) {
                    for (uint32_t by = 0; by < 16; ++by) {
                        for (uint32_t bx = 0; bx < 16; ++bx) {
                            const uint8_t *blk = &dxt[(by * 16 + bx) * blkStride + (isDxt1 ? 0 : 8)];
                            uint16_t c0 = (uint16_t)blk[0] | ((uint16_t)blk[1] << 8);
                            uint16_t c1 = (uint16_t)blk[2] | ((uint16_t)blk[3] << 8);
                            uint32_t bits = (uint32_t)blk[4] | ((uint32_t)blk[5] << 8) | ((uint32_t)blk[6] << 16) | ((uint32_t)blk[7] << 24);
                            uint8_t pr[4], pg[4], pb[4];
                            pr[0] = (uint8_t)(((c0 >> 11) & 0x1F) * 255 / 31); pg[0] = (uint8_t)(((c0 >> 5) & 0x3F) * 255 / 63); pb[0] = (uint8_t)((c0 & 0x1F) * 255 / 31);
                            pr[1] = (uint8_t)(((c1 >> 11) & 0x1F) * 255 / 31); pg[1] = (uint8_t)(((c1 >> 5) & 0x3F) * 255 / 63); pb[1] = (uint8_t)((c1 & 0x1F) * 255 / 31);
                            pr[2] = (uint8_t)((2 * pr[0] + pr[1]) / 3); pg[2] = (uint8_t)((2 * pg[0] + pg[1]) / 3); pb[2] = (uint8_t)((2 * pb[0] + pb[1]) / 3);
                            pr[3] = (uint8_t)((pr[0] + 2 * pr[1]) / 3); pg[3] = (uint8_t)((pg[0] + 2 * pg[1]) / 3); pb[3] = (uint8_t)((pb[0] + 2 * pb[1]) / 3);
                            for (uint32_t py = 0; py < 4; ++py) {
                                for (uint32_t px = 0; px < 4; ++px) {
                                    uint32_t cd = (bits >> ((py * 4 + px) * 2)) & 3U;
                                    size_t di = ((by * 4 + py) * 64 + (bx * 4 + px)) * 4;
                                    bgra[di + 0] = pb[cd]; bgra[di + 1] = pg[cd]; bgra[di + 2] = pr[cd]; bgra[di + 3] = 0xFF;
                                }
                            }
                        }
                    }
                    EncodeBgra64ToPng(&bgra.front(), outPng);
                }
            }
            return;
        }
        off += mipBytes; cw /= 2; ch /= 2;
    }
}
static void EnsureSelfContainedIconPng(const GameMeta &meta, std::vector<uint8_t> &pngIcon) {
    (void)meta;
    if (!IsValidPngBytes(pngIcon, 65536)) {
        pngIcon.clear();
    }
}
static bool ExtractPngFromNxeChunk(const std::vector<uint8_t> &chunk, std::vector<uint8_t> &outPng) {
    if (chunk.size() < 16) return false;
    uint32_t sz1 = RdBE32(&chunk.front());
    if (sz1 >= 16 && sz1 <= 16384 && (size_t)8 + sz1 <= chunk.size()) {
        if (chunk[8] == 0x89 && chunk[9] == 0x50 && chunk[10] == 0x4E && chunk[11] == 0x47) {
            outPng.assign(chunk.begin() + 8, chunk.begin() + 8 + sz1);
            return true;
        }
    }
    for (size_t i = 0; i + 16 <= chunk.size() && i <= 64; ++i) {
        if (chunk[i] == 0x89 && chunk[i + 1] == 0x50 && chunk[i + 2] == 0x4E && chunk[i + 3] == 0x47) {
            size_t rem = std::min<size_t>(chunk.size() - i, 16384);
            outPng.assign(chunk.begin() + i, chunk.begin() + i + rem);
            return true;
        }
    }
    return false;
}

static void WriteDualHeaderPngs(uint8_t *live, const std::vector<uint8_t> &nxeIconChunk, const GameMeta &meta, std::vector<uint8_t> &workingPng) {
    workingPng.clear();
    if (!nxeIconChunk.empty()) {
        ExtractPngFromNxeChunk(nxeIconChunk, workingPng);
    }
    if (!IsValidPngBytes(workingPng, 65536) && IsValidPngBytes(meta.pngIcon, 65536)) {
        workingPng = meta.pngIcon;
    }
    EnsureSelfContainedIconPng(meta, workingPng);
    if (!IsValidPngBytes(workingPng, 65536)) return;

    uint32_t pLen = (uint32_t)workingPng.size();
    if (pLen > 16384) {
        std::vector<uint8_t> fitted;
        FitPngTo16KB(&workingPng.front(), pLen, fitted);
        if (fitted.empty() || fitted.size() > 16384) return;
        workingPng.swap(fitted);
        pLen = (uint32_t)workingPng.size();
    }

    memset(live + 0x1712, 0, 0x5712 - 0x1712);
    memset(live + 0x5712, 0, 0xB000 - 0x5712);

    WriteBE32(live + 0x1712, pLen);
    WriteBE32(live + 0x1716, pLen);
    WriteBE32(live + 0x5712, pLen);
    WriteBE32(live + 0x5716, pLen);

    memcpy(live + 0x171A, &workingPng.front(), pLen);
    memcpy(live + 0x571A, &workingPng.front(), pLen);
}
static UINT MortonIndex2D(UINT x, UINT y) {
    UINT idx = 0, bit = 1;
    while (x > 0 || y > 0) {
        if (x & 1U) idx |= bit;
        bit <<= 1;
        if (y & 1U) idx |= bit;
        bit <<= 1;
        x >>= 1;
        y >>= 1;
    }
    return idx;
}

static bool DecodeRawDxtBlockToPngEx(const uint8_t *src, uint32_t srcBytes, UINT dim, bool isDxt35, bool swizzled, std::vector<uint8_t> &outPng) {
    outPng.clear();
    if (!src || (dim != 64 && dim != 128)) return false;
    UINT bw = dim / 4, bh = dim / 4;
    UINT needBlocks = bw * bh;
    UINT blkStride = isDxt35 ? 16U : 8U;
    if ((uint64_t)needBlocks * blkStride > (uint64_t)srcBytes) return false;
    UINT argbBytes = dim * dim * 4;
    void *physMem = XPhysicalAlloc(argbBytes, MAXULONG_PTR, 128, PAGE_READWRITE);
    if (!physMem) return false;
    uint32_t *dstPixels = (uint32_t *)physMem;
    for (UINT by = 0; by < bh; ++by) {
        for (UINT bx = 0; bx < bw; ++bx) {
            UINT blockSlot = swizzled ? MortonIndex2D(bx, by) : (by * bw + bx);
            if ((uint64_t)(blockSlot + 1) * blkStride > (uint64_t)srcBytes) blockSlot = by * bw + bx;
            const uint8_t *rawBlk = src + (size_t)blockSlot * blkStride;
            const uint8_t *blk = isDxt35 ? (rawBlk + 8) : rawBlk;
            uint16_t c0 = (uint16_t)blk[0] | ((uint16_t)blk[1] << 8);
            uint16_t c1 = (uint16_t)blk[2] | ((uint16_t)blk[3] << 8);
            uint32_t bits = (uint32_t)blk[4] | ((uint32_t)blk[5] << 8) | ((uint32_t)blk[6] << 16) | ((uint32_t)blk[7] << 24);
            uint32_t pal[4];
            uint32_t r0 = ((c0 >> 11) & 0x1F) * 255 / 31;
            uint32_t g0 = ((c0 >> 5) & 0x3F) * 255 / 63;
            uint32_t b0 = (c0 & 0x1F) * 255 / 31;
            uint32_t r1 = ((c1 >> 11) & 0x1F) * 255 / 31;
            uint32_t g1 = ((c1 >> 5) & 0x3F) * 255 / 63;
            uint32_t b1 = (c1 & 0x1F) * 255 / 31;
            pal[0] = 0xFF000000U | (r0 << 16) | (g0 << 8) | b0;
            pal[1] = 0xFF000000U | (r1 << 16) | (g1 << 8) | b1;
            if (!isDxt35 && c0 <= c1) {
                pal[2] = 0xFF000000U | (((r0 + r1) / 2) << 16) | (((g0 + g1) / 2) << 8) | ((b0 + b1) / 2);
                pal[3] = 0x00000000U;
            } else {
                pal[2] = 0xFF000000U | (((2 * r0 + r1) / 3) << 16) | (((2 * g0 + g1) / 3) << 8) | ((2 * b0 + b1) / 3);
                pal[3] = 0xFF000000U | (((r0 + 2 * r1) / 3) << 16) | (((g0 + 2 * g1) / 3) << 8) | ((b0 + 2 * b1) / 3);
            }
            for (UINT py = 0; py < 4; ++py) {
                for (UINT px = 0; px < 4; ++px) {
                    uint32_t code = (bits >> ((py * 4 + px) * 2)) & 3U;
                    uint32_t pxCol = pal[code];
                    if (isDxt35) {
                        uint8_t a4 = (rawBlk[(py * 4 + px) / 2] >> (((py * 4 + px) & 1) * 4)) & 0x0FU;
                        uint32_t a8 = (uint32_t)(a4 * 17U);
                        pxCol = (a8 << 24) | (pxCol & 0x00FFFFFFU);
                    }
                    dstPixels[(by * 4 + py) * dim + (bx * 4 + px)] = pxCol;
                }
            }
        }
    }
    IDirect3DTexture9 tex;
    XGSetTextureHeader(dim, dim, 1, 0, D3DFMT_LIN_A8R8G8B8, 0, 0, XGHEADER_CONTIGUOUS_MIP_OFFSET, 0, &tex, NULL, NULL);
    XGOffsetResourceAddress(&tex, physMem);
    IDirect3DSurface9 *pSurf = NULL;
    if (SUCCEEDED(tex.GetSurfaceLevel(0, &pSurf)) && pSurf) {
        ID3DXBuffer *pPng = NULL;
        if (SUCCEEDED(D3DXSaveSurfaceToFileInMemory(&pPng, D3DXIFF_PNG, pSurf, NULL, NULL)) && pPng) {
            DWORD pSz = pPng->GetBufferSize();
            const uint8_t *pPtr = (const uint8_t *)pPng->GetBufferPointer();
            if (pSz > 8 && pSz <= 65536 && pPtr) {
                outPng.assign(pPtr, pPtr + pSz);
            }
            pPng->Release();
        }
        pSurf->Release();
    }
    XPhysicalFree(physMem);
    return !outPng.empty();
}

static bool DecodeRawArgbToPng(const uint8_t *src, uint32_t srcBytes, UINT dim, int pixMode, bool swizzled, std::vector<uint8_t> &outPng) {
    // pixMode: 0=A8R8G8B8, 1=A4R4G4B4, 2=A1R5G5B5, 3=X1R5G5B5, 4=R5G6B5
    outPng.clear();
    if (!src || (dim != 64 && dim != 128)) return false;
    UINT bpp = (pixMode == 0) ? 4U : 2U;
    if ((uint64_t)dim * dim * bpp > (uint64_t)srcBytes) return false;
    UINT argbBytes = dim * dim * 4;
    void *physMem = XPhysicalAlloc(argbBytes, MAXULONG_PTR, 128, PAGE_READWRITE);
    if (!physMem) return false;
    uint32_t *dstPixels = (uint32_t *)physMem;
    for (UINT y = 0; y < dim; ++y) {
        for (UINT x = 0; x < dim; ++x) {
            UINT sIdx = swizzled ? MortonIndex2D(x, y) : (y * dim + x);
            if ((uint64_t)(sIdx + 1) * bpp > (uint64_t)srcBytes) sIdx = y * dim + x;
            if (pixMode == 1) {
                uint16_t v = (uint16_t)src[sIdx * 2] | ((uint16_t)src[sIdx * 2 + 1] << 8);
                uint32_t a = ((v >> 12) & 0xF) * 17U;
                uint32_t r = ((v >> 8) & 0xF) * 17U;
                uint32_t g = ((v >> 4) & 0xF) * 17U;
                uint32_t b = (v & 0xF) * 17U;
                dstPixels[y * dim + x] = (a << 24) | (r << 16) | (g << 8) | b;
            } else if (pixMode == 2 || pixMode == 3) {
                uint16_t v = (uint16_t)src[sIdx * 2] | ((uint16_t)src[sIdx * 2 + 1] << 8);
                uint32_t a = (pixMode == 3 || (v & 0x8000U)) ? 255U : 0U;
                uint32_t r = ((v >> 10) & 0x1F) * 255U / 31U;
                uint32_t g = ((v >> 5) & 0x1F) * 255U / 31U;
                uint32_t b = (v & 0x1F) * 255U / 31U;
                dstPixels[y * dim + x] = (a << 24) | (r << 16) | (g << 8) | b;
            } else if (pixMode == 4) {
                uint16_t v = (uint16_t)src[sIdx * 2] | ((uint16_t)src[sIdx * 2 + 1] << 8);
                uint32_t r = ((v >> 11) & 0x1F) * 255U / 31U;
                uint32_t g = ((v >> 5) & 0x3F) * 255U / 63U;
                uint32_t b = (v & 0x1F) * 255U / 31U;
                dstPixels[y * dim + x] = 0xFF000000U | (r << 16) | (g << 8) | b;
            } else {
                const uint8_t *p = src + (size_t)sIdx * 4;
                dstPixels[y * dim + x] = ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[0];
            }
        }
    }
    IDirect3DTexture9 tex;
    XGSetTextureHeader(dim, dim, 1, 0, D3DFMT_LIN_A8R8G8B8, 0, 0, XGHEADER_CONTIGUOUS_MIP_OFFSET, 0, &tex, NULL, NULL);
    XGOffsetResourceAddress(&tex, physMem);
    IDirect3DSurface9 *pSurf = NULL;
    if (SUCCEEDED(tex.GetSurfaceLevel(0, &pSurf)) && pSurf) {
        ID3DXBuffer *pPng = NULL;
        if (SUCCEEDED(D3DXSaveSurfaceToFileInMemory(&pPng, D3DXIFF_PNG, pSurf, NULL, NULL)) && pPng) {
            DWORD pSz = pPng->GetBufferSize();
            const uint8_t *pPtr = (const uint8_t *)pPng->GetBufferPointer();
            if (pSz > 8 && pSz <= 65536 && pPtr) outPng.assign(pPtr, pPtr + pSz);
            pPng->Release();
        }
        pSurf->Release();
    }
    XPhysicalFree(physMem);
    return !outPng.empty();
}

static bool DecodeRawDxtBlockToPng(const uint8_t *src, uint32_t srcBytes, UINT dim, bool isDxt35, std::vector<uint8_t> &outPng) {
    if (DecodeRawDxtBlockToPngEx(src, srcBytes, dim, isDxt35, false, outPng)) return true;
    return DecodeRawDxtBlockToPngEx(src, srcBytes, dim, isDxt35, true, outPng);
}
static bool ExtractImageFromXbxOrBuffer(const uint8_t *buf, uint32_t len, std::vector<uint8_t> &outPng) {
    outPng.clear();
    if (!buf || len < 16) return false;

    // 1. Direct or fitted PNG buffer
    if (buf[0] == 0x89 && buf[1] == 0x50 && buf[2] == 0x4E && buf[3] == 0x47) {
        uint32_t exLen = FindExactPngLength(buf, len);
        uint32_t useLen = (exLen >= 16 && exLen <= len) ? exLen : len;
        if (useLen <= 16384 && IsValidPngBytes(std::vector<uint8_t>(buf, buf + useLen), 16384)) {
            outPng.assign(buf, buf + useLen);
            return true;
        }
        FitPngTo16KB(buf, useLen, outPng);
        if (IsValidPngBytes(outPng, 32768)) return true;
        outPng.clear();
    }

    // 2. XPR0 container: embedded PNG first, then DXT1 / DXT3/5 decoding
    if (len >= 12 && memcmp(buf, "XPR0", 4) == 0) {
        for (uint32_t off = 4; off + 16 <= len; ++off) {
            if (buf[off] == 0x89 && buf[off + 1] == 0x50 && buf[off + 2] == 0x4E && buf[off + 3] == 0x47) {
                uint32_t exLen = FindExactPngLength(buf + off, len - off);
                uint32_t useLen = (exLen >= 16 && exLen <= len - off) ? exLen : (len - off);
                if (useLen <= 16384 && IsValidPngBytes(std::vector<uint8_t>(buf + off, buf + off + useLen), 16384)) {
                    outPng.assign(buf + off, buf + off + useLen);
                    return true;
                }
            }
        }
        uint32_t ds = RdLE32(buf + 8);
        if (ds < len) {
            uint32_t rem = len - ds;
            if (ds >= 0x1C) {
                uint32_t fmtReg = RdLE32(buf + 0x18);
                uint8_t d3dFmt = (uint8_t)((fmtReg >> 8) & 0xFF);
                UINT xw = 1U << ((fmtReg >> 20) & 0x0F);
                UINT xh = 1U << ((fmtReg >> 24) & 0x0F);
                UINT xdim = (xw == xh && (xw == 64 || xw == 128)) ? xw : 0;
                if (xdim > 0) {
                    if (d3dFmt == 0x0C && DecodeRawDxtBlockToPngEx(buf + ds, rem, xdim, false, false, outPng) && IsValidPngBytes(outPng, 65536)) return true;
                    if ((d3dFmt == 0x0E || d3dFmt == 0x0F) && DecodeRawDxtBlockToPngEx(buf + ds, rem, xdim, true, false, outPng) && IsValidPngBytes(outPng, 65536)) return true;
                    if ((d3dFmt == 0x06 || d3dFmt == 0x12) && DecodeRawArgbToPng(buf + ds, rem, xdim, 0, (d3dFmt == 0x06), outPng) && IsValidPngBytes(outPng, 65536)) return true;
                    if ((d3dFmt == 0x04 || d3dFmt == 0x10) && DecodeRawArgbToPng(buf + ds, rem, xdim, 1, (d3dFmt == 0x04), outPng) && IsValidPngBytes(outPng, 65536)) return true;
                    if ((d3dFmt == 0x02 || d3dFmt == 0x1D) && DecodeRawArgbToPng(buf + ds, rem, xdim, 2, (d3dFmt == 0x02), outPng) && IsValidPngBytes(outPng, 65536)) return true;
                    if ((d3dFmt == 0x03 || d3dFmt == 0x1C) && DecodeRawArgbToPng(buf + ds, rem, xdim, 3, (d3dFmt == 0x03), outPng) && IsValidPngBytes(outPng, 65536)) return true;
                    if ((d3dFmt == 0x05 || d3dFmt == 0x11) && DecodeRawArgbToPng(buf + ds, rem, xdim, 4, (d3dFmt == 0x05), outPng) && IsValidPngBytes(outPng, 65536)) return true;
                    outPng.clear();
                }
            }
            if (rem == 65536 && DecodeRawArgbToPng(buf + ds, rem, 128, 0, true, outPng) && IsValidPngBytes(outPng, 65536)) return true;
            outPng.clear();
            if (rem == 32768 && DecodeRawArgbToPng(buf + ds, rem, 128, 1, true, outPng) && IsValidPngBytes(outPng, 65536)) return true;
            outPng.clear();
            if (rem == 16384 && DecodeRawDxtBlockToPngEx(buf + ds, rem, 128, true, false, outPng) && IsValidPngBytes(outPng, 65536)) return true;
            outPng.clear();
            if (rem >= 8192 && DecodeRawDxtBlockToPngEx(buf + ds, rem, 128, false, false, outPng) && IsValidPngBytes(outPng, 65536)) return true;
            outPng.clear();
            if (rem == 4096 && DecodeRawDxtBlockToPngEx(buf + ds, rem, 64, true, false, outPng) && IsValidPngBytes(outPng, 65536)) return true;
            outPng.clear();
            if (rem >= 2048 && DecodeRawDxtBlockToPngEx(buf + ds, rem, 64, false, false, outPng) && IsValidPngBytes(outPng, 65536)) return true;
            outPng.clear();
        }
    }

    // 3. DDS or raw linear DXT1/DXT35 fallback
    const uint8_t *rawP = (len >= 128 && memcmp(buf, "DDS ", 4) == 0) ? (buf + 128) : buf;
    uint32_t rawLen = (rawP == buf) ? len : (len - 128);
    if (rawLen == 16384 && DecodeRawDxtBlockToPngEx(rawP, rawLen, 128, true, false, outPng) && IsValidPngBytes(outPng, 65536)) return true;
    outPng.clear();
    if (rawLen >= 8192 && DecodeRawDxtBlockToPngEx(rawP, rawLen, 128, false, false, outPng) && IsValidPngBytes(outPng, 65536)) return true;
    outPng.clear();
    if (rawLen == 4096 && DecodeRawDxtBlockToPngEx(rawP, rawLen, 64, true, false, outPng) && IsValidPngBytes(outPng, 65536)) return true;
    outPng.clear();
    if (rawLen >= 2048 && DecodeRawDxtBlockToPngEx(rawP, rawLen, 64, false, false, outPng) && IsValidPngBytes(outPng, 65536)) return true;
    outPng.clear();

    // 4. Fitted 16KB PNG fallback
    FitPngTo16KB(buf, len, outPng);
    if (IsValidPngBytes(outPng, 65536)) return true;

    outPng.clear();
    return false;
}
static void ExtractIconFromDiscAssets(DiscStream *disc, uint32_t rootSector, uint32_t rootSize, std::vector<uint8_t> &nxeIconChunk, std::vector<uint8_t> &pngIcon) {
    if (!nxeIconChunk.empty() || !pngIcon.empty()) return;
    std::vector<std::pair<uint32_t, uint32_t> > dq;
    dq.push_back(std::make_pair(rootSector, rootSize));
    uint32_t ddsSec = 0, ddsSz = 0;
    for (size_t qi = 0; qi < dq.size() && qi < 128 && pngIcon.empty() && nxeIconChunk.empty(); ++qi) {
        std::vector<XisoDirEntry> ents; ListXisoDirectory(disc, dq[qi].first, dq[qi].second, ents);
        for (size_t i = 0; i < ents.size(); ++i) {
            if (ents[i].isDir) { dq.push_back(std::make_pair(ents[i].sector, ents[i].size)); continue; }
            if (_stricmp(ents[i].name.c_str(), "nxeart") == 0 && ents[i].size >= 0x8008) {
                std::vector<uint8_t> hdr(0x8008, 0);
                if (disc->ReadBytes((uint64_t)ents[i].sector * SECTOR_SIZE, &hdr.front(), 0x8008)) {
                    uint32_t sz1 = RdBE32(&hdr.front()), sz2 = RdBE32(&hdr.front() + 4);
                    if (sz1 > 8 && sz1 <= 16384 && sz2 <= 16384 && hdr.at(8) == 0x89 && hdr.at(9) == 0x50) { nxeIconChunk = hdr; return; }
                }
            } else {
                bool isPriorityPng = (_stricmp(ents[i].name.c_str(), "icon.png") == 0);
                bool isPriorityXbx = (_stricmp(ents[i].name.c_str(), "titleimage.xbx") == 0) ||
                                     (_stricmp(ents[i].name.c_str(), "saveimage.xbx") == 0);
                bool isIconDds = (_stricmp(ents[i].name.c_str(), "icon.dds") == 0);
                if (isPriorityPng && ents[i].size >= 16 && ents[i].size <= 2097152 && pngIcon.empty()) {
                    std::vector<uint8_t> rawPng((size_t)ents[i].size, 0);
                    if (disc->ReadBytes((uint64_t)ents[i].sector * SECTOR_SIZE, &rawPng.front(), rawPng.size())) {
                        std::vector<uint8_t> fitted;
                        FitPngTo16KB(&rawPng.front(), (uint32_t)rawPng.size(), fitted);
                        if (!fitted.empty() && IsValidPngBytes(fitted, 16384)) {
                            pngIcon.swap(fitted);
                        }
                    }
                } else if (isPriorityXbx && ents[i].size >= 16 && ents[i].size <= 524288 && pngIcon.empty()) {
                    std::vector<uint8_t> rawXbx((size_t)ents[i].size, 0);
                    if (disc->ReadBytes((uint64_t)ents[i].sector * SECTOR_SIZE, &rawXbx.front(), rawXbx.size())) {
                        std::vector<uint8_t> exPng;
                        if (ExtractImageFromXbxOrBuffer(&rawXbx.front(), (uint32_t)rawXbx.size(), exPng) && IsValidPngBytes(exPng, 65536)) {
                            std::vector<uint8_t> fitted;
                            FitPngTo16KB(&exPng.front(), (uint32_t)exPng.size(), fitted);
                            if (!fitted.empty() && IsValidPngBytes(fitted, 16384)) pngIcon.swap(fitted);
                            else if (IsValidPngBytes(exPng, 16384)) pngIcon.swap(exPng);
                        }
                    }
                } else if (isIconDds && ents[i].size > 64 && ddsSec == 0) {
                    ddsSec = ents[i].sector; ddsSz = ents[i].size;
                }
            }
        }
    }
    if (pngIcon.empty() && nxeIconChunk.empty() && ddsSec > 0 && ddsSz > 0) {
        DecodeDds64ToPng(disc, ddsSec, ddsSz, pngIcon);
        if (pngIcon.empty() && ddsSz <= 2097152) {
            std::vector<uint8_t> rawDds((size_t)ddsSz, 0);
            if (disc->ReadBytes((uint64_t)ddsSec * SECTOR_SIZE, &rawDds.front(), rawDds.size())) {
                FitPngTo16KB(&rawDds.front(), (uint32_t)rawDds.size(), pngIcon);
            }
        }
    }
}
static void ResolveAndWriteGodIconAndHash(
    uint8_t *live,
    size_t liveSize,
    std::vector<uint8_t> &nxeIconChunk,
    GameMeta &meta,
    const unsigned char *chosenPng,
    unsigned int chosenPngLen,
    bool allowExistingHdrCand,
    GodLogCallback logFn
);
static DiscStream *OpenGodDiscStreamHelper(const char *hdrPath);
int ConvertToGodStandalone(const char *sourcePath, const char *contentRoot, const char *fallbackTitle, GodLogCallback logFn) {
    DiscStream *disc = NULL;
    bool srcIsCdrom = (_strnicmp(sourcePath, "Cdrom0:", 7) == 0);
    DWORD attr = srcIsCdrom ? FILE_ATTRIBUTE_NORMAL : GetFileAttributesA(sourcePath);
    if (!srcIsCdrom && attr == INVALID_FILE_ATTRIBUTES) {
        if (logFn) logFn("\x8D" "Error:\x9D" " Source path not found: %s\n", sourcePath);
        return 1;
    }

    bool srcIsDir = !srcIsCdrom && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
    std::string godDataDir = std::string(sourcePath) + ".data";
    DWORD godDataAttr = (!srcIsCdrom && !srcIsDir) ? GetFileAttributesA(godDataDir.c_str()) : INVALID_FILE_ATTRIBUTES;
    bool srcIsGod = (godDataAttr != INVALID_FILE_ATTRIBUTES && (godDataAttr & FILE_ATTRIBUTE_DIRECTORY));

    if (srcIsCdrom) {
        RawCdromStream *cd = new RawCdromStream();
        if (!cd->Open(logFn)) {
            delete cd;
            if (logFn) logFn("\x8D" "Error:\x9D" " Cannot read optical disc Cdrom0:\n");
            return 1;
        }
        disc = cd;
    } else if (srcIsDir) {
        if (logFn) logFn("Scanning extracted folder: %s...\n", sourcePath);
        disc = new VirtualFolderStream(sourcePath, logFn); if (logFn) { logFn("  Folder scan complete!\n"); fflush(stdout); }
    } else if (srcIsGod) {
        disc = OpenGodDiscStreamHelper(sourcePath);
        if (!disc) {
            if (logFn) logFn("\x8D" "Error:\x9D" " Invalid or unreadable GOD package: %s\n", sourcePath);
            return 1;
        }
    } else {
        SplitIsoStream *iso = new SplitIsoStream();
        if (!iso->Open(sourcePath)) {
            delete iso;
            if (logFn) logFn("\x8D" "Error:\x9D" " Invalid or unreadable XISO: %s\n", sourcePath);
            return 1;
        }
        disc = iso;
    }

    uint8_t sec32[2048];
    if (!disc->ReadBytes(32 * SECTOR_SIZE, sec32, sizeof(sec32)) || memcmp(sec32, "MICROSOFT*XBOX*MEDIA", 20) != 0) {
        delete disc;
        if (logFn) logFn("\x8D" "Error:\x9D" " Missing XISO volume descriptor\n");
        return 1;
    }

    uint32_t rootSector = Swap32(*(uint32_t *)&sec32[20]);
    uint32_t rootSize = Swap32(*(uint32_t *)&sec32[24]);

    std::string cleanRoot = contentRoot;
    while (!cleanRoot.empty() && (cleanRoot[cleanRoot.size() - 1] == '\\' || cleanRoot[cleanRoot.size() - 1] == '/'))
        cleanRoot.resize(cleanRoot.size() - 1);

    if (logFn) logFn("  Reading XISO root directory...\n");
    std::vector<XisoDirEntry> rootEntries;
    ListXisoDirectory(disc, rootSector, rootSize, rootEntries);

    const XisoDirEntry *contentEntry = NULL;
    const XisoDirEntry *execEntry = NULL;
    bool isXbe = false;

    for (size_t i = 0; i < rootEntries.size(); ++i) {
        if (rootEntries[i].isDir && _stricmp(rootEntries[i].name.c_str(), "Content") == 0) contentEntry = &rootEntries[i];
        else if (!rootEntries[i].isDir && _stricmp(rootEntries[i].name.c_str(), "default.xex") == 0) { execEntry = &rootEntries[i]; isXbe = false; }
        else if (!rootEntries[i].isDir && _stricmp(rootEntries[i].name.c_str(), "default.xbe") == 0) { execEntry = &rootEntries[i]; isXbe = true; }
    }

    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        std::string hostContent0 = std::string(sourcePath);
        if (!hostContent0.empty() && hostContent0[hostContent0.size() - 1] != '\\') hostContent0 += "\\";
        hostContent0 += "Content\\0000000000000000";
        DWORD cAttr = GetFileAttributesA(hostContent0.c_str());
        if (cAttr != INVALID_FILE_ATTRIBUTES && (cAttr & FILE_ATTRIBUTE_DIRECTORY)) {
            if (logFn) logFn("Detected folder Content\\0000000000000000! Installing to %s...\n", cleanRoot.c_str());
            VirtualFolderStream *cStream = new VirtualFolderStream(hostContent0, NULL);
            if (cStream) {
                std::vector<uint8_t> s32v(2048, 0);
                uint8_t *s32 = &s32v.front();
                if (cStream->ReadBytes(32 * SECTOR_SIZE, s32, 2048) && memcmp(s32, "MICROSOFT*XBOX*MEDIA", 20) == 0) {
                    ExtractXisoTree(cStream, Swap32(*(uint32_t *)(s32 + 20)), Swap32(*(uint32_t *)(s32 + 24)), cleanRoot, logFn);
                }
                delete cStream;
            }
        }
    }
    if (contentEntry) {
        std::vector<XisoDirEntry> sub;
        ListXisoDirectory(disc, contentEntry->sector, contentEntry->size, sub);
        for (size_t i = 0; i < sub.size(); ++i) {
            if (sub[i].isDir && strcmp(sub[i].name.c_str(), "0000000000000000") == 0) {
                if (logFn) logFn("Detected DLC/Install Content folder! Extracting packages...\n");
                if (!ExtractXisoTree(disc, sub[i].sector, sub[i].size, cleanRoot, logFn)) {
                    delete disc;
                    return 1;
                }
                std::vector<XisoDirEntry> pkgCheck;
                ListXisoDirectory(disc, sub[i].sector, sub[i].size, pkgCheck);
                if (!pkgCheck.empty() && SumNonContentBytes(disc, rootSector, rootSize, true) < 150ULL * 1024ULL * 1024ULL) {
                    if (logFn) logFn("Install/DLC disc complete (no standalone GOD required).\n");
                    delete disc;
                    return 0;
                }
            }
        }
    }

    XisoDirEntry fallbackXbe;
    if (!execEntry) {
        std::vector<std::pair<uint32_t, uint32_t> > dirQueue;
        dirQueue.push_back(std::make_pair(rootSector, rootSize));
        uint32_t bestXbeSz = 0;
        for (size_t qIdx = 0; qIdx < dirQueue.size() && qIdx < 64; ++qIdx) {
            std::vector<XisoDirEntry> curList;
            ListXisoDirectory(disc, dirQueue[qIdx].first, dirQueue[qIdx].second, curList);
            for (size_t i = 0; i < curList.size(); ++i) {
                if (curList[i].isDir) {
                    dirQueue.push_back(std::make_pair(curList[i].sector, curList[i].size));
                } else {
                    size_t nlen = curList[i].name.size();
                    if (nlen > 4 && _strnicmp(curList[i].name.c_str() + nlen - 4, ".xbe", 4) == 0) {
                        if (!execEntry || _stricmp(curList[i].name.c_str(), "default.xbe") == 0 || curList[i].size > bestXbeSz) {
                            fallbackXbe = curList[i];
                            execEntry = &fallbackXbe;
                            isXbe = true;
                            bestXbeSz = curList[i].size;
                        }
                    }
                }
            }
        }
    }

    std::vector<uint8_t> nxeIconChunk;
    for (size_t i = 0; i < rootEntries.size(); ++i) {
        if (!rootEntries[i].isDir && _stricmp(rootEntries[i].name.c_str(), "nxeart") == 0 && rootEntries[i].size >= 0x971A) {
            std::vector<uint8_t> nxeBuf(0x971A - 0x1712, 0);
            if (disc->ReadBytes((uint64_t)rootEntries[i].sector * SECTOR_SIZE + 0x1712, &nxeBuf.front(), nxeBuf.size())) {
                const uint8_t *np = &nxeBuf.front();
                uint32_t sz1 = RdBE32(np), sz2 = RdBE32(np + 4);
                if (sz1 > 8 && sz1 <= 16384 && sz2 <= 16384 && *(np + 8) == 0x89 && *(np + 9) == 0x50) {
                    nxeIconChunk = nxeBuf;
                }
            }
            break;
        }
    }
    if (logFn) logFn("  Parsing executable metadata...\n");
    GameMeta meta;
    meta.titleId = 0; memset(meta.mediaId, 0, sizeof(meta.mediaId));
    meta.discNum = 1; meta.totalDiscs = 1; meta.platform = 0; meta.execType = 0;
    memset(meta.titleName, 0, sizeof(meta.titleName));
    if (!execEntry || !(isXbe ? ParseXbeMetadata(disc, execEntry->sector, execEntry->size, meta) : ParseXexMetadata(disc, execEntry->sector, execEntry->size, meta))) {
        if (!execEntry) {
            delete disc;
            if (logFn) logFn("\x8D" "Error:\x9D" " Neither default.xex nor default.xbe found\n");
            return 1;
        }
        meta.titleId = 0x584807D1;
        meta.discNum = 1;
        meta.totalDiscs = 1;
        if (logFn) logFn("Note: Using fallback executable metadata\n");
    }
    if (!IsValidPngBytes(meta.pngIcon, 65536)) {
        ExtractIconFromDiscAssets(disc, rootSector, rootSize, nxeIconChunk, meta.pngIcon);
    }
    if (const char *dbName = LookupTitleById(meta.titleId)) {
        for (int k = 0; k < 127 && dbName[k]; ++k) { meta.titleName[k] = (wchar_t)(unsigned char)dbName[k]; meta.titleName[k + 1] = 0; }
    }

    std::vector<wchar_t> cleanWV(128, 0);
    wchar_t *cleanW = &cleanWV.front();
    int cwIdx = 0;
    for (int i = 0; i < 127 && meta.titleName[i]; ++i) {
        wchar_t wc = meta.titleName[i];
        if (wc == 0x2122 || wc == 0x00AE || wc == 0x00A9) continue;
        cleanW[cwIdx++] = (wc >= 32 && wc < 0xD800) ? wc : L' ';
    }
    while (cwIdx > 0 && cleanW[cwIdx - 1] == L' ') cleanW[--cwIdx] = 0;
    if (cwIdx == 0 && fallbackTitle) {
        CleanFallbackTitleToWchar(fallbackTitle, cleanW, cwIdx);
    }
    if (cwIdx == 0) wcscpy(cleanW, L"Xbox Game");
    memcpy(meta.titleName, cleanW, 128 * sizeof(wchar_t));

    std::vector<char> tidHexV(16, 0), midHexV(40, 0), dispTitleV(128, 0);
    char *tidHex = &tidHexV.front(), *midHex = &midHexV.front(), *dispTitle = &dispTitleV.front();
    for (int ti = 0; ti < 127 && meta.titleName[ti]; ++ti) dispTitle[ti] = (meta.titleName[ti] >= 32 && meta.titleName[ti] < 127) ? (char)meta.titleName[ti] : ' ';
    if (!dispTitle[0]) strncpy(dispTitle, "Xbox Game", 127);
    _snprintf(tidHex, 16, "%08X", meta.titleId);
    for (int mi = 0; mi < 16; ++mi) _snprintf(midHex + mi * 2, 3, "%02X", meta.mediaId[mi]);

    std::vector<char> godDirV(512, 0), dataDirV(512, 0), hdrPathV(512, 0);
    char *godDir = &godDirV.front(), *dataDir = &dataDirV.front(), *hdrPath = &hdrPathV.front();
    _snprintf(godDir, 512, "%s\\%s\\%s", cleanRoot.c_str(), tidHex, isXbe ? "00005000" : "00007000");
    _snprintf(dataDir, 512, "%s\\%s.data", godDir, midHex);
    _snprintf(hdrPath, 512, "%s\\%s", godDir, midHex);
    if (logFn) logFn("  Creating output folder: %s...\n", dataDir);
    ForceCreateDirectoryTree(dataDir);

    uint64_t totalBytes = (attr & FILE_ATTRIBUTE_DIRECTORY) ? disc->TotalBytes() : ComputeUsedXisoBytes(disc, rootSector, rootSize, disc->TotalBytes());
    uint64_t totalBlocks = (totalBytes + BLOCK_SIZE - 1) / BLOCK_SIZE;
    uint32_t partCount = (uint32_t)((totalBlocks + DATA_BLOCKS_PER_PART - 1) / DATA_BLOCKS_PER_PART);
    if (partCount == 0) partCount = 1;

    uint8_t *blockBuf = (uint8_t *)malloc((size_t)(BLOCKS_PER_SUBTABLE * BLOCK_SIZE));
    uint8_t *masterTbl = (uint8_t *)malloc((size_t)BLOCK_SIZE);
    uint8_t *subTbls = (uint8_t *)malloc((size_t)(SUBTABLES_PER_PART * BLOCK_SIZE));
    std::vector<uint8_t> allMhts((size_t)partCount * (size_t)BLOCK_SIZE, 0);
    if (!blockBuf || !masterTbl || !subTbls) {
        if (blockBuf) free(blockBuf);
        if (masterTbl) free(masterTbl);
        if (subTbls) free(subTbls);
        delete disc;
        return 1;
    }

    std::vector<uint8_t> topHashV(20, 0);
    uint8_t *topHash = &topHashV.front();
    uint64_t totalContainerBytes = 0;

    if (logFn) logFn("Title: %s [%s] | Parts: %u\n", dispTitle, tidHex, partCount);
    for (uint32_t part = 0; part < partCount; ++part) {
        if (logFn) logFn("  Writing Data%04u (%u of %u)...\n", part, part + 1, partCount);
        std::vector<char> partPathV(512, 0); char *partPath = &partPathV.front();
        _snprintf(partPath, 512, "%s\\Data%04u", dataDir, part);
        HANDLE hPart = CreateFileA(partPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hPart == INVALID_HANDLE_VALUE) { free(blockBuf); free(masterTbl); free(subTbls); delete disc; return 1; }

        memset(masterTbl, 0, (size_t)BLOCK_SIZE);
        memset(subTbls, 0, (size_t)(SUBTABLES_PER_PART * BLOCK_SIZE));

        uint64_t partStart = (uint64_t)part * DATA_BLOCKS_PER_PART;
        uint64_t blocksHere = std::min<uint64_t>(DATA_BLOCKS_PER_PART, totalBlocks - partStart);
        uint32_t subsHere = (uint32_t)((blocksHere + BLOCKS_PER_SUBTABLE - 1) / BLOCKS_PER_SUBTABLE);
        uint64_t hdrBlocks = 1ULL + subsHere; DWORD wHdr = 0; WriteFile(hPart, masterTbl, (DWORD)BLOCK_SIZE, &wHdr, NULL);
        DWORD lastTick = GetTickCount();
        for (uint32_t subIdx = 0; subIdx < subsHere; ++subIdx) {
            uint64_t subStart = (uint64_t)subIdx * BLOCKS_PER_SUBTABLE;
            uint32_t chunkBlocks = (uint32_t)std::min<uint64_t>(BLOCKS_PER_SUBTABLE, blocksHere - subStart);
            size_t chunkBytes = (size_t)chunkBlocks * (size_t)BLOCK_SIZE;
            uint64_t gBlock = partStart + subStart;
            DWORD now = GetTickCount();
            if (logFn && (now - lastTick >= 750 || subIdx + 1 == subsHere)) {
                lastTick = now; uint64_t done = std::min<uint64_t>((gBlock + chunkBlocks) * BLOCK_SIZE, totalBytes);
                unsigned int pct = totalBytes > 0 ? (unsigned int)((done * 100ULL) / totalBytes) : 100;
                logFn("GOD [%s | %s | %s]: %u%% (%.1f / %.1f MB) [Part %u/%u]\n", dispTitle, tidHex, fallbackTitle ? fallbackTitle : sourcePath, pct, done / (1024.0 * 1024.0), totalBytes / (1024.0 * 1024.0), part + 1, partCount);
            }
            DWORD wSub = 0, written = 0;
            if (!disc->ReadBytes(gBlock * BLOCK_SIZE, blockBuf, chunkBytes)) { CloseHandle(hPart); free(blockBuf); free(masterTbl); free(subTbls); delete disc; return 1; }
            uint8_t *subBase = subTbls + ((size_t)subIdx * (size_t)BLOCK_SIZE);
            for (uint32_t eb = 0; eb < chunkBlocks; ++eb) ComputeSha1(blockBuf + ((size_t)eb * (size_t)BLOCK_SIZE), (size_t)BLOCK_SIZE, subBase + ((size_t)eb * 20));
            if (!WriteFile(hPart, subBase, (DWORD)BLOCK_SIZE, &wSub, NULL) || wSub != (DWORD)BLOCK_SIZE || !WriteFile(hPart, blockBuf, (DWORD)chunkBytes, &written, NULL) || written != (DWORD)chunkBytes) { CloseHandle(hPart); free(blockBuf); free(masterTbl); free(subTbls); delete disc; return 1; }
        }
        for (uint32_t s = 0; s < subsHere; ++s) ComputeSha1(subTbls + ((size_t)s * (size_t)BLOCK_SIZE), (size_t)BLOCK_SIZE, masterTbl + ((size_t)s * 20));
        memcpy(&allMhts[(size_t)part * (size_t)BLOCK_SIZE], masterTbl, (size_t)BLOCK_SIZE);
        LARGE_INTEGER li; li.QuadPart = 0; SetFilePointerEx(hPart, li, NULL, FILE_BEGIN); DWORD w1 = 0; WriteFile(hPart, masterTbl, (DWORD)BLOCK_SIZE, &w1, NULL);
        CloseHandle(hPart);
        totalContainerBytes += (hdrBlocks + blocksHere) * BLOCK_SIZE;
    }

    std::vector<uint8_t> nextMhtSha1V(20, 0);
    uint8_t *nextMhtSha1 = &nextMhtSha1V.front();
    for (int p = (int)partCount - 1; p >= 0; --p) {
        uint8_t *mhtPtr = &allMhts[(size_t)p * (size_t)BLOCK_SIZE];
        if (p + 1 < (int)partCount) {
            memcpy(mhtPtr + 203 * 20, nextMhtSha1, 20);
            std::vector<char> partPathV(512, 0); char *partPath = &partPathV.front();
            _snprintf(partPath, 512, "%s\\Data%04d", dataDir, p);
            HANDLE hUpd = CreateFileA(partPath, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (hUpd != INVALID_HANDLE_VALUE) {
                DWORD wUpd = 0;
                WriteFile(hUpd, mhtPtr, (DWORD)BLOCK_SIZE, &wUpd, NULL);
                CloseHandle(hUpd);
            }
        }
        ComputeSha1(mhtPtr, (size_t)BLOCK_SIZE, nextMhtSha1);
    }
    memcpy(topHash, nextMhtSha1, 20);

    free(blockBuf); free(masterTbl); free(subTbls); delete disc;

    uint8_t *live = (uint8_t *)calloc(1, 0xB000);
    if (!live) return 1;
    memcpy(live, "LIVE", 4); for (int bOff = 0x04; bOff < 0x104; bOff += 32) memcpy(live + bOff, "ByromWasHereUnlockingYourGODGame", 32); live[0x237] = 0x01; live[0x23B] = 0x01; memset(live + 0x23C, 0xFF, 8); live[0x247] = 0x01;
    memset(live + 0x22C, 0xFF, 8);

    WriteBE32(live + 0x340, 0x0000AD0E);
    WriteBE32(live + 0x344, isXbe ? 0x00005000 : 0x00007000);
    WriteBE32(live + 0x348, 0x00000002);
    WriteBE64(live + 0x34C, 0ULL);
    uint32_t mId32 = *(uint32_t *)meta.mediaId; WriteBE32(live + 0x354, isXbe ? 0U : (mId32 ? mId32 : meta.titleId));
    WriteBE32(live + 0x360, meta.titleId);
    *(live + 0x364) = 0x00;
    *(live + 0x365) = 0x00;
    *(live + 0x366) = meta.discNum > 0 ? meta.discNum : 1;
    *(live + 0x367) = meta.totalDiscs > 0 ? meta.totalDiscs : 1;

    *(live + 0x379) = 0x24;
    *(live + 0x37A) = 0x05;
    *(live + 0x37B) = 0x05;
    *(live + 0x37C) = 0x11;
    memcpy(live + 0x37D, topHash, 20);
    *(live + 0x391) = 0x00;
    *(live + 0x392) = (uint8_t)((totalBlocks >> 16) & 0xFF);
    *(live + 0x393) = (uint8_t)((totalBlocks >> 8) & 0xFF);
    *(live + 0x394) = (uint8_t)(totalBlocks & 0xFF);

    WriteBE32(live + 0x39D, partCount);
    WriteBE64(live + 0x3A1, totalContainerBytes);
    WriteBE32(live + 0x3A9, 0x00000001);


    if (IsValidTitleCandidate(meta.titleName)) {
        memset(live + 0x411, 0, 0x900);
        memset(live + 0x1691, 0, 0x80);
        for (int k = 0; k < 63 && meta.titleName[k]; ++k) {
            uint16_t ch = (uint16_t)meta.titleName[k];
            live[0x411 + k * 2] = (uint8_t)(ch >> 8); live[0x411 + k * 2 + 1] = (uint8_t)(ch & 0xFF);
            live[0x1691 + k * 2] = (uint8_t)(ch >> 8); live[0x1691 + k * 2 + 1] = (uint8_t)(ch & 0xFF);
        }
        if (logFn) logFn("  Updated placeholder title name in LIVE header!\n");
    }
    ResolveAndWriteGodIconAndHash(live, 0xB000, nxeIconChunk, meta, NULL, 0, false, logFn);

    HANDLE hHdr = CreateFileA(hdrPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hHdr == INVALID_HANDLE_VALUE) { free(live); return 1; }
    DWORD hw = 0;
    WriteFile(hHdr, live, 0xB000, &hw, NULL);
    CloseHandle(hHdr);
    free(live);

    if (logFn) logFn("GOD Ready: %s\n", hdrPath);
    return 0;
}

class GodDiscStream : public DiscStream {
    std::string dataDir; uint64_t totalDataBytes; uint64_t baseOffset; uint64_t partDataBlocks; uint32_t cachedPart; HANDLE cachedHandle;
    bool ReadRawGod(uint64_t offset, void *buf, size_t len) {
        memset(buf, 0, len); if (offset >= totalDataBytes) return true;
        uint8_t *dst = (uint8_t *)buf; size_t rem = len;
        if (offset + rem > totalDataBytes) rem = (size_t)(totalDataBytes - offset);
        while (rem > 0) {
            uint64_t dataBlock = offset / BLOCK_SIZE; size_t blockOff = (size_t)(offset % BLOCK_SIZE);
            uint32_t partIdx = (uint32_t)(dataBlock / partDataBlocks); uint64_t blockInPart = dataBlock % partDataBlocks;
            uint64_t leadHashes = 2ULL; uint64_t physOff = (leadHashes + (blockInPart / BLOCKS_PER_SUBTABLE) + blockInPart) * BLOCK_SIZE + blockOff;
            if (cachedPart != partIdx) {
                if (cachedHandle != INVALID_HANDLE_VALUE) { CloseHandle(cachedHandle); cachedHandle = INVALID_HANDLE_VALUE; }
                std::vector<char> pBuf(512, 0); char *pPath = &pBuf.front(); _snprintf(pPath, 512, "%s\\Data%04u", dataDir.c_str(), partIdx);
                cachedHandle = CreateFileA(pPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
                if (cachedHandle == INVALID_HANDLE_VALUE) return false; cachedPart = partIdx;
            }
            size_t maxContig = (size_t)((BLOCKS_PER_SUBTABLE - (blockInPart % BLOCKS_PER_SUBTABLE)) * BLOCK_SIZE - blockOff);
            size_t chunk = rem < maxContig ? rem : maxContig;
            LARGE_INTEGER li; li.QuadPart = (LONGLONG)physOff; SetFilePointerEx(cachedHandle, li, NULL, FILE_BEGIN);
            DWORD rb = 0; if (!ReadFile(cachedHandle, dst, (DWORD)chunk, &rb, NULL) || rb == 0) return false;
            dst += rb; offset += rb; rem -= rb;
            if (rb < (DWORD)chunk) break;
        }
        return rem == 0;
    }
public:
    GodDiscStream() : totalDataBytes(0), baseOffset(0), partDataBlocks(DATA_BLOCKS_PER_PART), cachedPart(0xFFFFFFFF), cachedHandle(INVALID_HANDLE_VALUE) {}
    ~GodDiscStream() { Close(); }
    void Close() {
        if (cachedHandle != INVALID_HANDLE_VALUE) { CloseHandle(cachedHandle); cachedHandle = INVALID_HANDLE_VALUE; }
        cachedPart = 0xFFFFFFFF;
    }
    bool OpenDataDir(const char *dirPath) {
        Close();
        if (!dirPath || !*dirPath) return false;
        dataDir = dirPath;
        uint64_t total = 0;
        partDataBlocks = DATA_BLOCKS_PER_PART;
        for (uint32_t p = 0; p < 64; ++p) {
            std::vector<char> pb(512, 0);
            _snprintf(&pb.front(), 512, "%s\\Data%04u", dataDir.c_str(), p);
            HANDLE ph = CreateFileA(&pb.front(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (ph == INVALID_HANDLE_VALUE) break;
            LARGE_INTEGER pSz;
            BOOL okSz = GetFileSizeEx(ph, &pSz);
            CloseHandle(ph);
            if (!okSz || pSz.QuadPart <= (LONGLONG)BLOCK_SIZE) break;
            uint64_t physBlocks = (uint64_t)pSz.QuadPart / BLOCK_SIZE;
            if (p == 0 && physBlocks >= 41821ULL) partDataBlocks = 204ULL * 204ULL;
            if (physBlocks <= 2ULL) break;
            uint64_t remBlocks = physBlocks - 1ULL;
            uint64_t subTables = (remBlocks + BLOCKS_PER_SUBTABLE) / (BLOCKS_PER_SUBTABLE + 1ULL);
            uint64_t dataBlocks = (remBlocks > subTables) ? (remBlocks - subTables) : 0;
            if (dataBlocks > partDataBlocks) dataBlocks = partDataBlocks;
            total += dataBlocks * BLOCK_SIZE;
        }
        if (total == 0) return false;
        totalDataBytes = total;
        baseOffset = 0;
        const uint64_t offsets[4] = { 0ULL, 0x2080000ULL, 0xFD90000ULL, 0x18300000ULL };
        char magic[20] = {0};
        for (size_t i = 0; i < 4; ++i) {
            if (totalDataBytes > offsets[i] + 32 * SECTOR_SIZE + 20) {
                if (ReadRawGod(offsets[i] + 32 * SECTOR_SIZE, magic, 20) && memcmp(magic, "MICROSOFT*XBOX*MEDIA", 20) == 0) {
                    baseOffset = offsets[i];
                    break;
                }
            }
        }
        return true;
    }
    bool Open(const char *hdrPath) {
        HANDLE h = CreateFileA(hdrPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER fsz; if (!GetFileSizeEx(h, &fsz) || fsz.QuadPart != 0xB000) { CloseHandle(h); return false; }
        uint8_t hdr[0x3B0]; DWORD rb = 0; if (!ReadFile(h, hdr, sizeof(hdr), &rb, NULL) || rb != sizeof(hdr)) { CloseHandle(h); return false; } CloseHandle(h);
        if (memcmp(hdr, "LIVE", 4) != 0 && memcmp(hdr, "CON ", 4) != 0 && memcmp(hdr, "PIRS", 4) != 0) return false;
        dataDir = std::string(hdrPath) + ".data";
        uint64_t total = 0;
        partDataBlocks = DATA_BLOCKS_PER_PART;
        for (uint32_t p = 0; p < 64; ++p) {
            std::vector<char> pb(512, 0);
            _snprintf(&pb.front(), 512, "%s\\Data%04u", dataDir.c_str(), p);
            HANDLE ph = CreateFileA(&pb.front(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (ph == INVALID_HANDLE_VALUE) break;
            LARGE_INTEGER pSz;
            BOOL okSz = GetFileSizeEx(ph, &pSz);
            CloseHandle(ph);
            if (!okSz || pSz.QuadPart <= (LONGLONG)BLOCK_SIZE) break;
            uint64_t physBlocks = (uint64_t)pSz.QuadPart / BLOCK_SIZE;
            if (p == 0 && physBlocks >= 41821ULL) {
                partDataBlocks = 204ULL * 204ULL; // 41616 blocks (Iso2God / retail GOD)
            }
            if (physBlocks <= 2ULL) break;
            uint64_t remBlocks = physBlocks - 1ULL;
            uint64_t subTables = (remBlocks + BLOCKS_PER_SUBTABLE) / (BLOCKS_PER_SUBTABLE + 1ULL);
            uint64_t dataBlocks = (remBlocks > subTables) ? (remBlocks - subTables) : 0;
            if (dataBlocks > partDataBlocks) dataBlocks = partDataBlocks;
            total += dataBlocks * BLOCK_SIZE;
        }
        if (total == 0) return false;
        totalDataBytes = total;
        baseOffset = 0;
        const uint64_t offsets[4] = { 0ULL, 0x2080000ULL, 0xFD90000ULL, 0x18300000ULL };
        char magic[20] = {0};
        for (size_t i = 0; i < 4; ++i) {
            if (totalDataBytes > offsets[i] + 32 * SECTOR_SIZE + 20) {
                if (ReadRawGod(offsets[i] + 32 * SECTOR_SIZE, magic, 20) && memcmp(magic, "MICROSOFT*XBOX*MEDIA", 20) == 0) {
                    baseOffset = offsets[i];
                    break;
                }
            }
        }
        return true;
    }
    uint64_t TotalBytes() const { return (totalDataBytes > baseOffset) ? (totalDataBytes - baseOffset) : 0; }
    uint64_t RawTotalBytes() const { return totalDataBytes; }
    bool ReadRawBytes(uint64_t offset, void *buf, size_t len) { return ReadRawGod(offset, buf, len); }
    bool ReadBytes(uint64_t offset, void *buf, size_t len) {
        return ReadRawGod(baseOffset + offset, buf, len);
    }
};

static std::string SanitizeFolderName(const char *raw) {
    std::string out; if (!raw) return "Xbox_Game";
    for (size_t i = 0; raw[i] && out.size() < 42; ++i) {
        char c = raw[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '_') out += c;
    }
    while (!out.empty() && out[out.size() - 1] == ' ') out.resize(out.size() - 1);
    return out.empty() ? "Xbox_Game" : out;
}

static bool CopyFileBuffered(const std::string &srcPath, const std::string &dstPath) {
    size_t sl = dstPath.find_last_of("\\/");
    if (sl != std::string::npos && sl > 0) ForceCreateDirectoryTree(dstPath.substr(0, sl).c_str());
    HANDLE hIn = CreateFileA(srcPath.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hIn == INVALID_HANDLE_VALUE) return false;
    HANDLE hOut = CreateFileA(dstPath.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hOut == INVALID_HANDLE_VALUE) { CloseHandle(hIn); return false; }
    std::vector<uint8_t> buf(512 * 1024);
    DWORD rd = 0, wr = 0;
    bool ok = true;
    while (ReadFile(hIn, &buf.front(), (DWORD)buf.size(), &rd, NULL) && rd > 0) {
        if (!WriteFile(hOut, &buf.front(), rd, &wr, NULL) || wr != rd) { ok = false; break; }
    }
    CloseHandle(hIn);
    CloseHandle(hOut);
    return ok;
}

static bool CopyDirRecursiveFiltered(const std::string &srcDir, const std::string &dstDir, bool skipSysUpdateAndContent, GodLogCallback logFn, int &fileCount) {
    ForceCreateDirectoryTree(dstDir.c_str());
    std::string pat = srcDir + (srcDir.empty() || srcDir[srcDir.size() - 1] == '\\' ? "*" : "\\*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return true;
    bool ok = true;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        std::string sChild = srcDir + (srcDir[srcDir.size() - 1] == '\\' ? "" : "\\") + fd.cFileName;
        std::string dChild = dstDir + (dstDir[dstDir.size() - 1] == '\\' ? "" : "\\") + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (skipSysUpdateAndContent && _stricmp(fd.cFileName, "$SystemUpdate") == 0) {
                if (logFn) logFn("  Stripped $SystemUpdate\n");
                continue;
            }
            if (skipSysUpdateAndContent && _stricmp(fd.cFileName, "Content") == 0) {
                continue; // Handled separately by CleanAndInstallFolderExtras
            }
            if (!CopyDirRecursiveFiltered(sChild, dChild, false, logFn, fileCount)) { ok = false; break; }
        } else {
            if (!CopyFileBuffered(sChild, dChild)) { ok = false; break; }
            fileCount++;
            if (logFn && (fileCount % 50 == 0)) logFn("  Copied %d files...\n", fileCount);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return ok;
}

static void CleanAndInstallFolderExtras(const std::string &gameFolder, const std::string &destContentRoot, bool removeEmbeddedAfterInstall, GodLogCallback logFn) {
    std::string sysUpd = gameFolder + "\\$SystemUpdate";
    if (GetFileAttributesA(sysUpd.c_str()) != INVALID_FILE_ATTRIBUTES) {
        DeletePathRecursive(sysUpd.c_str());
        if (logFn) logFn("  Stripped $SystemUpdate\n");
    }
    std::string embContent = gameFolder + "\\Content\\0000000000000000";
    DWORD attr = GetFileAttributesA(embContent.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        if (logFn) logFn("  Auto-installing embedded Content\\0000000000000000 -> %s...\n", destContentRoot.c_str());
        int installedFiles = 0;
        if (CopyDirRecursiveFiltered(embContent, destContentRoot, false, logFn, installedFiles)) {
            if (logFn) logFn("  Installed %d embedded Content file(s)!\n", installedFiles);
            if (removeEmbeddedAfterInstall) {
                DeletePathRecursive((gameFolder + "\\Content").c_str());
                if (logFn) logFn("  Cleaned embedded Content folder.\n");
            }
        }
    }
}

static std::string NegotiateSaveProfileId(const std::string &drv, const uint8_t *hdr) {
    // 1. Prefer the currently signed-in local offline profile (slot 0..3)
    for (DWORD u = 0; u < 4; ++u) {
        XUSER_SIGNIN_INFO sinfo;
        ZeroMemory(&sinfo, sizeof(sinfo));
        if (XUserGetSigninInfo(u, XUSER_GET_SIGNIN_INFO_OFFLINE_XUID_ONLY, &sinfo) == ERROR_SUCCESS && sinfo.xuid != 0) {
            char pHex[24];
            _snprintf(pHex, sizeof(pHex), "%016I64X", (unsigned __int64)sinfo.xuid);
            return std::string(pHex);
        }
    }
    // 2. If not signed in, prefer the save's embedded profile if that profile exists on the console
    std::string embProf;
    bool hasEmb = false;
    for (int b = 0; b < 8; ++b) if (hdr[0x371 + b] != 0) { hasEmb = true; break; }
    if (hasEmb) {
        char pHex[24];
        _snprintf(pHex, sizeof(pHex), "%02X%02X%02X%02X%02X%02X%02X%02X",
            hdr[0x371], hdr[0x372], hdr[0x373], hdr[0x374], hdr[0x375], hdr[0x376], hdr[0x377], hdr[0x378]);
        embProf = pHex;
        if (GetFileAttributesA((drv + "Content\\" + embProf).c_str()) != INVALID_FILE_ATTRIBUTES ||
            GetFileAttributesA((std::string("Hdd1:\\Content\\") + embProf).c_str()) != INVALID_FILE_ATTRIBUTES) {
            return embProf;
        }
    }
    // 3. Otherwise pick the first E000* profile found on destination drive or Hdd1:
    const char *scanRoots[2]; scanRoots[0] = drv.c_str(); scanRoots[1] = "Hdd1:\\";
    for (int r = 0; r < 2; ++r) {
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA((std::string(scanRoots[r]) + "Content\\E000*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && strlen(fd.cFileName) == 16) {
                    std::string found(fd.cFileName);
                    FindClose(h);
                    return found;
                }
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }
    return hasEmb ? embProf : std::string("0000000000000000");
}

static bool Hex16ToBytes8(const std::string &hex, uint8_t out[8]) {
    if (hex.size() != 16) return false;
    for (int i = 0; i < 8; ++i) {
        char pair[3] = { hex[i * 2], hex[i * 2 + 1], 0 };
        out[i] = (uint8_t)strtoul(pair, NULL, 16);
    }
    return true;
}

static int TryInstallStandaloneStfsPackage(const char *sourcePath, const std::string &drv, GodLogCallback logFn) {
    HANDLE hf = CreateFileA(sourcePath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return -1;
    uint8_t hdr[0x400] = {0};
    DWORD rd = 0;
    BOOL okR = ReadFile(hf, hdr, sizeof(hdr), &rd, NULL);
    CloseHandle(hf);
    if (!okR || rd < 0x380) return -1;
    if (memcmp(hdr, "LIVE", 4) != 0 && memcmp(hdr, "CON ", 4) != 0 && memcmp(hdr, "PIRS", 4) != 0) return -1;

    uint32_t cType = RdBE32(&hdr[0x344]);
    uint32_t tid = RdBE32(&hdr[0x360]);
    std::string profile = "0000000000000000";
    if (cType == 0x00000001U) {
        profile = NegotiateSaveProfileId(drv, hdr);
    }
    const char *fn = strrchr(sourcePath, '\\');
    std::string fileName = fn ? (fn + 1) : sourcePath;
    char dstPath[512];
    _snprintf(dstPath, sizeof(dstPath), "%sContent\\%s\\%08X\\%08X\\%s", drv.c_str(), profile.c_str(), tid, cType, fileName.c_str());
    if (_stricmp(sourcePath, dstPath) == 0) {
        if (logFn) logFn("  STFS package already installed at %s\n", dstPath);
        return 0;
    }
    if (logFn) logFn("  Installing STFS package (TID %08X / Type %08X / Profile %s) -> %s...\n", tid, cType, profile.c_str(), dstPath);
    if (!CopyFileBuffered(sourcePath, dstPath)) {
        if (logFn) logFn("\x8D" "Error:\x9D" " Failed to copy STFS package to %s\n", dstPath);
        return 1;
    }
    // If this is a Save Game being restored to a different profile, re-bind Profile ID (0x371) & rehash header SHA-1 (0x32C)
    uint8_t targetProfBytes[8] = {0};
    if (cType == 0x00000001U && Hex16ToBytes8(profile, targetProfBytes) && memcmp(&hdr[0x371], targetProfBytes, 8) != 0) {
        FILE *wf = fopen(dstPath, "r+b");
        if (wf) {
            uint32_t rawHdrSz = RdBE32(&hdr[0x340]);
            uint32_t hdrSz = (rawHdrSz >= 0xA000 && rawHdrSz <= 0x20000) ? ((rawHdrSz + 0xFFFU) & ~0xFFFU) : 0xA000U;
            std::vector<uint8_t> fullHdr(hdrSz, 0);
            if (fread(&fullHdr.front(), 1, hdrSz, wf) == hdrSz) {
                memcpy(&fullHdr[0x371], targetProfBytes, 8);
                uint8_t sha[20] = {0};
                ComputeSha1(&fullHdr[0x344], hdrSz - 0x344, sha);
                memcpy(&fullHdr[0x32C], sha, 20);
                fseek(wf, 0, SEEK_SET);
                fwrite(&fullHdr.front(), 1, hdrSz, wf);
                if (logFn) logFn("  Re-bound save Profile ID -> %s & rehashed header SHA-1 (0x32C).\n", profile.c_str());
            }
            fclose(wf);
        }
    }
    if (logFn) logFn("  STFS package installed!\n");
    return 0;
}

int ConvertUniversal(const char *sourcePath, const char *driveRoot, int outMode, const char *gamesDirName, const char *xgamesDirName, const char *isosDirName, const char *fallbackTitle, GodLogCallback logFn) {
    bool srcIsCdrom = (_strnicmp(sourcePath, "Cdrom0:", 7) == 0);
    DWORD attr = srcIsCdrom ? FILE_ATTRIBUTE_NORMAL : GetFileAttributesA(sourcePath);
    if (!srcIsCdrom && attr == INVALID_FILE_ATTRIBUTES) return 1;
    bool srcIsDir = !srcIsCdrom && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
    size_t slen = strlen(sourcePath);
    bool looksIso = !srcIsCdrom && !srcIsDir && (
        (slen > 4 && _stricmp(sourcePath + slen - 4, ".iso") == 0) ||
        (slen > 5 && _stricmp(sourcePath + slen - 5, ".xiso") == 0) ||
        (slen > 8 && _stricmp(sourcePath + slen - 8, ".iso.001") == 0) ||
        (slen > 8 && _stricmp(sourcePath + slen - 8, ".iso.000") == 0) ||
        (slen > 7 && _stricmp(sourcePath + slen - 7, ".iso.00") == 0)
    );
    bool srcIsGod = !srcIsCdrom && !srcIsDir && !looksIso;

    std::string drv = driveRoot; if (!drv.empty() && drv[drv.size() - 1] != '\\') drv += "\\";
    if (srcIsGod && GetFileAttributesA((std::string(sourcePath) + ".data").c_str()) == INVALID_FILE_ATTRIBUTES) {
        int stfsRc = TryInstallStandaloneStfsPackage(sourcePath, drv, logFn);
        if (stfsRc >= 0) return stfsRc;
    }

    DiscStream *disc = NULL;
    if (_strnicmp(sourcePath, "Cdrom0:", 7) == 0) { RawCdromStream *cd = new RawCdromStream(); if (!cd->Open(logFn)) { delete cd; return 1; } disc = cd; srcIsDir = false; }
    else if (srcIsDir) { if (logFn) logFn("Scanning folder: %s...\n", sourcePath); disc = new VirtualFolderStream(sourcePath, logFn); }
    else if (srcIsGod) { GodDiscStream *gs = new GodDiscStream(); if (!gs->Open(sourcePath)) { delete gs; return 1; } disc = gs; }
    else { SplitIsoStream *iso = new SplitIsoStream(); if (!iso->Open(sourcePath)) { delete iso; return 1; } disc = iso; }

    std::vector<uint8_t> sec32v(2048, 0); uint8_t *s32 = &sec32v.front(); if (!disc->ReadBytes(32 * SECTOR_SIZE, s32, 2048) || memcmp(s32, "MICROSOFT*XBOX*MEDIA", 20) != 0) { delete disc; return 1; } uint32_t rootSector = Swap32(*(uint32_t *)(s32 + 20)), rootSize = Swap32(*(uint32_t *)(s32 + 24));
    std::vector<XisoDirEntry> rootEntries; ListXisoDirectory(disc, rootSector, rootSize, rootEntries);
    bool isXbe = false; const XisoDirEntry *execEntry = NULL;
    for (size_t i = 0; i < rootEntries.size(); ++i) {
        if (!rootEntries[i].isDir && _stricmp(rootEntries[i].name.c_str(), "default.xex") == 0) { execEntry = &rootEntries[i]; isXbe = false; }
        else if (!rootEntries[i].isDir && _stricmp(rootEntries[i].name.c_str(), "default.xbe") == 0) { execEntry = &rootEntries[i]; isXbe = true; }
    }
    GameMeta meta; meta.Reset();
    if (execEntry) { if (isXbe) ParseXbeMetadata(disc, execEntry->sector, execEntry->size, meta); else ParseXexMetadata(disc, execEntry->sector, execEntry->size, meta); }
    char uTidHex[16]; _snprintf(uTidHex, sizeof(uTidHex), "%08X", meta.titleId);
    std::vector<char> aBuf(128, 0); char *asciiTitle = &aBuf.front(); for (int i = 0; i < 127 && meta.titleName[i]; ++i) asciiTitle[i] = (char)(meta.titleName[i] & 0xFF); std::string cleanTitle = SanitizeFolderName(asciiTitle[0] ? asciiTitle : fallbackTitle);

    bool hasDeltaPatchXex = false;
    if (!isXbe) {
        for (size_t i = 0; i < rootEntries.size(); ++i) {
            size_t nlen = rootEntries[i].name.size();
            if (!rootEntries[i].isDir && nlen > 4 && _stricmp(rootEntries[i].name.c_str() + nlen - 4, ".xex") == 0 && rootEntries[i].size >= 0x20) {
                uint8_t xh[0x20] = {0};
                if (disc->ReadBytes((uint64_t)rootEntries[i].sector * SECTOR_SIZE, xh, 0x20) && memcmp(xh, "XEX2", 4) == 0) {
                    uint32_t mFlags = RdBE32(xh + 4);
                    if (mFlags & 0x00000008U) { hasDeltaPatchXex = true; break; }
                }
            }
        }
    }

    int effectiveMode = outMode;
    if (hasDeltaPatchXex && effectiveMode == OUT_MODE_GOD) {
        if (logFn) logFn("Delta-patch XEX detected -> routing to Extracted Folder (%s%s\\%s) for compatibility.\n", drv.c_str(), gamesDirName, cleanTitle.c_str());
        effectiveMode = OUT_MODE_FOLDER;
    }
    if (effectiveMode == OUT_MODE_GOD) { delete disc; std::string cRoot = drv + "Content\\0000000000000000"; return ConvertToGodStandalone(sourcePath, cRoot.c_str(), fallbackTitle, logFn); }
    if (effectiveMode == OUT_MODE_FOLDER) {
        std::string targetFolder = drv + (isXbe ? xgamesDirName : gamesDirName) + "\\" + cleanTitle;
        std::string destContentRoot = drv + "Content\\0000000000000000";
        if (srcIsDir) {
            delete disc;
            std::string normSrc = sourcePath;
            while (normSrc.size() > 3 && normSrc[normSrc.size() - 1] == '\\') normSrc.resize(normSrc.size() - 1);
            if (_stricmp(normSrc.c_str(), targetFolder.c_str()) == 0) {
                if (logFn) logFn("=== Cleaning Folder In-Place: %s [%s] ===\n", cleanTitle.c_str(), uTidHex);
                CleanAndInstallFolderExtras(targetFolder, destContentRoot, true, logFn);
                if (logFn) logFn("Folder cleanup complete!\n");
                return 0;
            }
            if (logFn) logFn("=== Organizing Folder: %s [%s] ===\nCopying to: %s...\n", cleanTitle.c_str(), uTidHex, targetFolder.c_str());
            int copiedFiles = 0;
            bool ok = CopyDirRecursiveFiltered(normSrc, targetFolder, true, logFn, copiedFiles);
            if (ok) {
                if (logFn) logFn("  Copied %d game file(s).\n", copiedFiles);
                CleanAndInstallFolderExtras(normSrc, destContentRoot, false, logFn);
                if (logFn) logFn("Folder organization complete!\n");
            }
            return ok ? 0 : 1;
        }
        if (logFn) logFn("=== Title: %s [%s] ===\nExtracting to: %s...\n", cleanTitle.c_str(), uTidHex, targetFolder.c_str());
        bool ok = ExtractXisoTree(disc, rootSector, rootSize, targetFolder, logFn);
        delete disc;
        if (ok) CleanAndInstallFolderExtras(targetFolder, destContentRoot, true, logFn);
        return ok ? 0 : 1;
    }
    std::string isoDir = drv + isosDirName;
    if (_strnicmp(isosDirName, "omni_", 5) != 0) isoDir += (isXbe ? "\\OG" : "\\360");
    ForceCreateDirectoryTree(isoDir.c_str());
    uint64_t totalIsoBytes = (srcIsDir || srcIsGod) ? disc->TotalBytes() : ComputeUsedXisoBytes(disc, rootSector, rootSize, disc->TotalBytes());
    bool splitParts = (totalIsoBytes > 0xF0000000ULL);
    uint8_t *buf = (uint8_t *)malloc(512 * 1024); if (!buf) { delete disc; return 1; }
    uint64_t off = 0, partWritten = 0; uint32_t partIdx = 1; HANDLE hOut = INVALID_HANDLE_VALUE; DWORD lastTick = GetTickCount();
    while (off < totalIsoBytes) {
        if (hOut == INVALID_HANDLE_VALUE || (splitParts && partWritten >= 0xF0000000ULL)) {
            if (hOut != INVALID_HANDLE_VALUE) { CloseHandle(hOut); partIdx++; partWritten = 0; }
            std::vector<char> oBuf(512, 0); char *outP = &oBuf.front(); if (splitParts) _snprintf(outP, 512, "%s\\%s.iso.%03u", isoDir.c_str(), cleanTitle.c_str(), partIdx); else _snprintf(outP, 512, "%s\\%s.iso", isoDir.c_str(), cleanTitle.c_str());
            hOut = CreateFileA(outP, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL); if (hOut == INVALID_HANDLE_VALUE) { free(buf); delete disc; return 1; }
        }
        size_t chunk = (totalIsoBytes - off) > (512 * 1024) ? (512 * 1024) : (size_t)(totalIsoBytes - off);
        DWORD written = 0; if (!disc->ReadBytes(off, buf, chunk) || !WriteFile(hOut, buf, (DWORD)chunk, &written, NULL) || written != (DWORD)chunk) { CloseHandle(hOut); free(buf); delete disc; return 1; }
        off += chunk; partWritten += chunk;
        if (logFn && (GetTickCount() - lastTick >= 750 || off == totalIsoBytes)) { lastTick = GetTickCount(); logFn("XISO [%s | %s]: %u%% (%.1f / %.1f MB)\n", cleanTitle.c_str(), uTidHex, (unsigned int)((off * 100ULL) / totalIsoBytes), off / (1024.0 * 1024.0), totalIsoBytes / (1024.0 * 1024.0)); }
    }
    if (hOut != INVALID_HANDLE_VALUE) CloseHandle(hOut); free(buf); delete disc; return 0;
}




int PatchGodStorageIcon(const char *hdrPath, GodLogCallback logFn) { return PatchGodStorageIconEx(hdrPath, NULL, logFn); }
struct IconCandidate {
    std::string label;
    std::vector<uint8_t> png;
};

static void TryAddPngCandidate(std::vector<IconCandidate> &list, const std::string &lbl, const std::vector<uint8_t> &raw) {
    if (!IsValidPngBytes(raw, 65536)) return;
    std::vector<uint8_t> finalPng = raw;
    if (finalPng.size() > 16376) {
        std::vector<uint8_t> fitted;
        FitPngTo16KB(&finalPng.front(), (uint32_t)finalPng.size(), fitted);
        if (IsValidPngBytes(fitted, 32768)) {
            finalPng.swap(fitted);
        } else if (finalPng.size() > 32768) {
            return;
        }
    }
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i].png.size() == finalPng.size() && memcmp(&list[i].png.front(), &finalPng.front(), finalPng.size()) == 0) return;
    }
    IconCandidate ic; ic.label = lbl; ic.png = finalPng;
    list.push_back(ic);
}

static void ScanOgSaveDirRecursive(
    const std::string &dirPath,
    const std::string &relPrefix,
    std::vector<IconCandidate> &outCandidates,
    int depth
) {
    if (depth > 4 || outCandidates.size() >= 12) return;
    std::string pat = dirPath;
    if (!pat.empty() && pat[pat.size() - 1] != '\\') pat += "\\";
    pat += "*";
    WIN32_FIND_DATAA fd;
    HANDLE hFind = FindFirstFileA(pat.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        std::string fullP = dirPath;
        if (!fullP.empty() && fullP[fullP.size() - 1] != '\\') fullP += "\\";
        fullP += fd.cFileName;
        std::string relP = relPrefix.empty() ? std::string(fd.cFileName) : (relPrefix + "\\" + fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            ScanOgSaveDirRecursive(fullP, relP, outCandidates, depth + 1);
        } else {
            size_t nlen = strlen(fd.cFileName);
            bool isXbx = (nlen >= 4 && _stricmp(fd.cFileName + nlen - 4, ".xbx") == 0);
            bool isDds = (nlen >= 4 && _stricmp(fd.cFileName + nlen - 4, ".dds") == 0);
            bool isPng = (nlen >= 4 && _stricmp(fd.cFileName + nlen - 4, ".png") == 0);
            if (!isXbx && !isDds && !isPng && _stricmp(fd.cFileName, "SaveImage.xbx") != 0 && _stricmp(fd.cFileName, "TitleImage.xbx") != 0) continue;
            FILE *of = fopen(fullP.c_str(), "rb");
            if (!of) continue;
            fseek(of, 0, SEEK_END);
            long fz = ftell(of);
            fseek(of, 0, SEEK_SET);
            if (fz >= 16 && fz <= 524288) {
                std::vector<uint8_t> sb((size_t)fz, 0);
                size_t sr = fread(&sb.front(), 1, sb.size(), of);
                std::vector<uint8_t> ogPng;
                if (ExtractImageFromXbxOrBuffer(&sb.front(), (uint32_t)sr, ogPng) && !ogPng.empty()) {
                    std::vector<uint8_t> fittedOg;
                    FitPngTo16KB(&ogPng.front(), (uint32_t)ogPng.size(), fittedOg);
                    if (IsValidPngBytes(fittedOg, 16384)) {
                        TryAddPngCandidate(outCandidates, std::string("OG Save [") + relP + "]", fittedOg);
                    } else if (IsValidPngBytes(ogPng, 16384)) {
                        TryAddPngCandidate(outCandidates, std::string("OG Save [") + relP + "]", ogPng);
                    }
                }
            }
            fclose(of);
        }
    } while (FindNextFileA(hFind, &fd));
    FindClose(hFind);
}

static void ScanSaveDataForIcons(uint32_t titleId, std::vector<IconCandidate> &outCandidates) {
    if (titleId == 0) return;
    char tidUpper[16] = {0};
    char tidLower[16] = {0};
    _snprintf(tidUpper, sizeof(tidUpper), "%08X", (unsigned int)titleId);
    _snprintf(tidLower, sizeof(tidLower), "%08x", (unsigned int)titleId);
    const char *tids[2] = { tidUpper, tidLower };
    const char *drives[] = { "Hdd1:\\", "Usb0:\\", "Usb1:\\", "Usb2:\\", "Game:\\", "HddX:\\", "HddY:\\" };

    for (int d = 0; d < 7; ++d) {
        if (GetFileAttributesA(drives[d]) == INVALID_FILE_ATTRIBUTES) continue;
        std::string contentRoot = std::string(drives[d]) + "Content\\";
        WIN32_FIND_DATAA pfd;
        HANDLE ph = FindFirstFileA((contentRoot + "*").c_str(), &pfd);
        if (ph != INVALID_HANDLE_VALUE) {
            do {
                if (!(pfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                if (pfd.cFileName[0] == '.') continue;
                if (_stricmp(pfd.cFileName, "0000000000000000") == 0) continue;
                for (int t = 0; t < 2; ++t) {
                    std::string saveDir = contentRoot + pfd.cFileName + "\\" + tids[t] + "\\00000001\\";
                    if (GetFileAttributesA(saveDir.c_str()) != INVALID_FILE_ATTRIBUTES) LogPrintf("  [SAVE SCAN] Checking %s\n", saveDir.c_str());
                    WIN32_FIND_DATAA sfd;
                    HANDLE sh = FindFirstFileA((saveDir + "*").c_str(), &sfd);
                    if (sh != INVALID_HANDLE_VALUE) {
                        do {
                            if (sfd.cFileName[0] == '.') continue;
                            std::string fullSave = saveDir + sfd.cFileName;
                            if (sfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                                ScanOgSaveDirRecursive(fullSave, std::string(pfd.cFileName) + "\\" + sfd.cFileName, outCandidates, 1);
                                continue;
                            }
                            FILE *sf = fopen(fullSave.c_str(), "rb");
                            if (sf) {
                                fseek(sf, 0, SEEK_END);
                                long fsz = ftell(sf);
                                fseek(sf, 0, SEEK_SET);
                                size_t readCap = (fsz > 0 && fsz < 0x80000L) ? (size_t)fsz : 0x80000U;
                                std::vector<uint8_t> sb(readCap, 0);
                                size_t sr = fread(&sb.front(), 1, sb.size(), sf);
                                fclose(sf);
                                LogPrintf("  [SAVE FILE] %s (%u / %ld bytes)\n", fullSave.c_str(), (unsigned int)sr, fsz);
                                bool foundPng = false;
                                for (size_t off = 0; off + 16 <= sr; off += 1) {
                                    if (sb[off] == 0x89 && sb[off+1] == 0x50 && sb[off+2] == 0x4E && sb[off+3] == 0x47) {
                                        uint32_t exactLen = FindExactPngLength(&sb[off], (uint32_t)(sr - off));
                                        if (exactLen >= 16 && exactLen <= 65536) {
                                            std::vector<uint8_t> png(sb.begin() + off, sb.begin() + off + exactLen);
                                            TryAddPngCandidate(outCandidates, std::string("360 Save [") + pfd.cFileName + "\\" + sfd.cFileName + "]", png);
                                            LogPrintf("  [ICON FOUND] 360 Save %s at 0x%X (%u bytes)\n", fullSave.c_str(), (unsigned int)off, (unsigned int)png.size());
                                            foundPng = true;
                                            break;
                                        }
                                    }
                                }
                                if (!foundPng && sr >= 0x40) {
                                    wchar_t tmpTitle[128] = {0};
                                    std::vector<uint8_t> xdbfPng;
                                    ScanBufferForXdbfTitle(&sb.front(), (uint32_t)sr, tmpTitle, &xdbfPng);
                                    if (IsValidPngBytes(xdbfPng, 65536)) {
                                        TryAddPngCandidate(outCandidates, std::string("360 Save XDBF [") + sfd.cFileName + "]", xdbfPng);
                                        LogPrintf("  [ICON FOUND] 360 Save XDBF %s (%u bytes)\n", fullSave.c_str(), (unsigned int)xdbfPng.size());
                                    }
                                }
                            }
                        } while (FindNextFileA(sh, &sfd));
                        FindClose(sh);
                    }
                }
            } while (FindNextFileA(ph, &pfd));
            FindClose(ph);
        }

        const char *ogRelRoots[] = {
            "Compatibility\\Xbox1\\UDATA\\",
            "Compatibility\\Xbox1\\TDATA\\",
            "UDATA\\",
            "TDATA\\"
        };
        for (int r = 0; r < 4; ++r) {
            for (int t = 0; t < 2; ++t) {
                std::string ogBase = std::string(drives[d]) + ogRelRoots[r] + tids[t];
                if (GetFileAttributesA(ogBase.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    LogPrintf("  [SAVE SCAN] Checking %s\n", ogBase.c_str());
                    ScanOgSaveDirRecursive(ogBase, std::string(ogRelRoots[r]) + tids[t], outCandidates, 0);
                }
            }
        }
    }
}
static void ScanAllExecutablesRecursive(
    DiscStream *disc,
    uint32_t rootSector,
    uint32_t rootSize,
    GameMeta &ioMeta,
    std::vector<IconCandidate> *outCands
) {
    if (!disc || rootSector == 0 || rootSize == 0) return;
    uint64_t totalBytesScanned = 0;
    const uint64_t MAX_SCAN_BYTES = 8ULL * 1024ULL * 1024ULL;
    std::vector<std::pair<uint32_t, uint32_t> > q;
    q.push_back(std::make_pair(rootSector, rootSize));
    for (size_t qi = 0; qi < q.size() && qi < 256; ++qi) {
        if ((qi & 7) == 0) Sleep(1);
        std::vector<XisoDirEntry> ents;
        if (!ListXisoDirectory(disc, q[qi].first, q[qi].second, ents)) continue;
        for (size_t i = 0; i < ents.size(); ++i) {
            if (ents[i].isDir) {
                if (ents[i].size > 0) q.push_back(std::make_pair(ents[i].sector, ents[i].size));
                continue;
            }
            size_t nlen = ents[i].name.size();
            bool isXex = (nlen >= 4 && _stricmp(ents[i].name.c_str() + nlen - 4, ".xex") == 0);
            bool isXbe = (nlen >= 4 && _stricmp(ents[i].name.c_str() + nlen - 4, ".xbe") == 0);
            if (!isXex && !isXbe) continue;
            GameMeta cur;
            cur.Reset();
            bool ok = isXex
                ? ParseXexMetadata(disc, ents[i].sector, ents[i].size, cur)
                : ParseXbeMetadata(disc, ents[i].sector, ents[i].size, cur);
            if (!ok) continue;
            if (ioMeta.titleId == 0 && cur.titleId != 0) ioMeta.titleId = cur.titleId;
            if (ioMeta.titleName[0] == 0 && cur.titleName[0] != 0) {
                wcsncpy(ioMeta.titleName, cur.titleName, 127);
                ioMeta.titleName[127] = 0;
            }
            if (!IsValidPngBytes(ioMeta.pngIcon, 65536) && IsValidPngBytes(cur.pngIcon, 65536)) {
                ioMeta.pngIcon = cur.pngIcon;
            }
            if (outCands && IsValidPngBytes(cur.pngIcon, 65536)) {
                TryAddPngCandidate(*outCands, std::string("Exec Icon [") + ents[i].name + "]", cur.pngIcon);
            }
        }
    }
}
int CollectGodIconCandidates(const char *hdrPath, GodIconChoice *outChoices, int maxChoices) {
    if (!hdrPath || !outChoices || maxChoices <= 0) return 0;
    HANDLE h = CreateFileA(hdrPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    std::vector<uint8_t> liveV(0xB000, 0);
    uint8_t *live = &liveV.front();
    DWORD rb = 0;
    BOOL okRead = ReadFile(h, live, 0xB000, &rb, NULL);
    CloseHandle(h);
    if (!okRead || rb != 0xB000) return 0;

    std::vector<IconCandidate> cands;
    GodDiscStream *disc = new GodDiscStream();
    uint32_t tid = RdBE32(live + 0x360);
    if (disc->Open(hdrPath)) {
        std::vector<uint8_t> s32V(2048, 0);
        if (disc->ReadBytes(32 * SECTOR_SIZE, &s32V.front(), 2048) && memcmp(&s32V.front(), "MICROSOFT*XBOX*MEDIA", 20) == 0) {
            uint32_t rootSec = Swap32(*(uint32_t *)(&s32V.front() + 20)), rootSz = Swap32(*(uint32_t *)(&s32V.front() + 24));
            std::vector<uint8_t> nxeChunk, discPng;
            ExtractIconFromDiscAssets(disc, rootSec, rootSz, nxeChunk, discPng);
            std::vector<uint8_t> nxePng;
            if (!nxeChunk.empty() && ExtractPngFromNxeChunk(nxeChunk, nxePng)) {
                TryAddPngCandidate(cands, "Disc NXEART PNG", nxePng);
            }
            if (IsValidPngBytes(discPng, 65536)) {
                TryAddPngCandidate(cands, "Disc Asset Icon", discPng);
            }
            std::vector<uint8_t> exPng;
            if (!nxeChunk.empty() && ExtractPngFromNxeChunk(nxeChunk, exPng)) TryAddPngCandidate(cands, "Disc NXEART PNG", exPng);
            if (IsValidPngBytes(discPng, 32768)) TryAddPngCandidate(cands, "Disc Asset PNG/DDS", discPng);
            GameMeta tmpMeta; tmpMeta.Reset();
            std::vector<XisoDirEntry> ents; ListXisoDirectory(disc, rootSec, rootSz, ents);
            for (size_t i = 0; i < ents.size(); ++i) {
                if (!ents[i].isDir && _stricmp(ents[i].name.c_str(), "default.xex") == 0) { ParseXexMetadata(disc, ents[i].sector, ents[i].size, tmpMeta); break; }
                if (!ents[i].isDir && _stricmp(ents[i].name.c_str(), "default.xbe") == 0) { ParseXbeMetadata(disc, ents[i].sector, ents[i].size, tmpMeta); break; }
            }
            if (!IsValidPngBytes(tmpMeta.pngIcon, 65536)) {
                std::vector<uint8_t> dummyNxe;
                ExtractIconFromDiscAssets(disc, rootSec, rootSz, dummyNxe, tmpMeta.pngIcon);
            }
            if (IsValidPngBytes(tmpMeta.pngIcon, 65536)) TryAddPngCandidate(cands, "Executable Icon", tmpMeta.pngIcon);
            if (tmpMeta.titleId != 0) tid = tmpMeta.titleId;
        }
    }
    delete disc;
    ScanSaveDataForIcons(tid, cands);
    uint32_t h1Len = RdBE32(live + 0x1712);
    if (h1Len >= 16 && h1Len <= 16384 && (size_t)0x171A + h1Len <= 0x5712) {
        std::vector<uint8_t> curPng(live + 0x171A, live + 0x171A + h1Len);
        TryAddPngCandidate(cands, "Current Header PNG", curPng);
    }
    uint32_t h2Len = RdBE32(live + 0x5712);
    if (h2Len >= 16 && h2Len <= 16384 && (size_t)0x571A + h2Len <= 0xB000) {
        std::vector<uint8_t> curPng2(live + 0x571A, live + 0x571A + h2Len);
        TryAddPngCandidate(cands, "Current Header PNG #2", curPng2);
    }
    int cnt = (int)std::min<size_t>((size_t)maxChoices, cands.size());
    for (int i = 0; i < cnt; ++i) {
        memset(&outChoices[i], 0, sizeof(GodIconChoice));
        _snprintf(outChoices[i].label, sizeof(outChoices[i].label) - 1, "%s", cands[i].label.c_str());
        size_t copySz = std::min<size_t>(sizeof(outChoices[i].png), cands[i].png.size());
        if (!cands[i].png.empty() && copySz > 0) memcpy(outChoices[i].png, &cands[i].png.front(), copySz);
        outChoices[i].pngLen = (unsigned int)copySz;
    }
    return cnt;
}


static const char *ICON_TEMP_DIR = "game:\\tmp_icons";
static const int MAX_STAGED_ICON_FILES = 32;

static void EnsureIconTempDir() {
    CreateDirectoryA("game:\\tmp_icons", NULL);
}

static void BuildStagedIconPath(int slotIdx, char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    int clamped = slotIdx;
    if (clamped < 0) clamped = 0;
    if (clamped >= MAX_STAGED_ICON_FILES) clamped = clamped % MAX_STAGED_ICON_FILES;
    _snprintf(buf, cap - 1, "%s\\icon_%02d.png", ICON_TEMP_DIR, clamped);
    buf[cap - 1] = '\0';
}

void CleanupStagedIconTempFiles(void) {
    char p[260];
    for (int i = 0; i < MAX_STAGED_ICON_FILES; ++i) {
        BuildStagedIconPath(i, p, sizeof(p));
        DeleteFileA(p);
    }
    RemoveDirectoryA(ICON_TEMP_DIR);
}

bool StageIconCandidateToTemp(int slotIdx, const unsigned char *pngBytes, unsigned int pngLen, char *outTempPath, unsigned int outTempPathCap) {
    if (!pngBytes || pngLen < 16 || pngLen > 65536) return false;
    EnsureIconTempDir();
    char p[260];
    BuildStagedIconPath(slotIdx, p, sizeof(p));
    HANDLE hf = CreateFileA(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(hf, pngBytes, pngLen, &written, NULL);
    CloseHandle(hf);
    if (!ok || written != pngLen) {
        DeleteFileA(p);
        return false;
    }
    if (outTempPath && outTempPathCap > 0) {
        _snprintf(outTempPath, outTempPathCap - 1, "%s", p);
        outTempPath[outTempPathCap - 1] = '\0';
    }
    return true;
}

int LoadStagedIconFromTemp(const char *tempPath, unsigned char *outPng, unsigned int maxPngLen) {
    if (!tempPath || !tempPath[0] || !outPng || maxPngLen < 16) return 0;
    HANDLE hf = CreateFileA(tempPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER fsz;
    if (!GetFileSizeEx(hf, &fsz) || fsz.QuadPart < 16 || fsz.QuadPart > (LONGLONG)maxPngLen || fsz.QuadPart > 65536) {
        CloseHandle(hf);
        return 0;
    }
    DWORD toRead = (DWORD)fsz.QuadPart;
    DWORD rd = 0;
    BOOL ok = ReadFile(hf, outPng, toRead, &rd, NULL);
    CloseHandle(hf);
    if (!ok || rd != toRead) return 0;
    return (int)rd;
}
static void ExtractAllDiscAndExecIcons(
    DiscStream *disc,
    uint32_t rootSector,
    uint32_t rootSize,
    GameMeta &ioMeta,
    std::vector<IconCandidate> &outCands
) {
    if (!disc || rootSector == 0 || rootSize == 0) return;
    // Priority pass: always check root default.xex, default.xbe, and nxeart first so they are never starved
    {
        std::vector<XisoDirEntry> rootEnts;
        if (ListXisoDirectory(disc, rootSector, rootSize, rootEnts)) {
            LogPrintf("  [ICON SCAN] Root entries: %u\n", (unsigned int)rootEnts.size());
            for (size_t i = 0; i < rootEnts.size(); ++i) {
                if (rootEnts[i].isDir || rootEnts[i].size == 0) continue;
                bool isDefXex = (_stricmp(rootEnts[i].name.c_str(), "default.xex") == 0);
                bool isDefXbe = (_stricmp(rootEnts[i].name.c_str(), "default.xbe") == 0);
                bool isNxe = (_stricmp(rootEnts[i].name.c_str(), "nxeart") == 0);
                if (isDefXex || isDefXbe) {
                    GameMeta cur;
                    cur.Reset();
                    bool ok = isDefXex
                        ? ParseXexMetadata(disc, rootEnts[i].sector, rootEnts[i].size, cur)
                        : ParseXbeMetadata(disc, rootEnts[i].sector, rootEnts[i].size, cur);
                    LogPrintf("  [ICON SCAN] %s (sec=%u sz=%u) ok=%d tid=%08X png=%u\n",
                        rootEnts[i].name.c_str(), (unsigned int)rootEnts[i].sector, (unsigned int)rootEnts[i].size,
                        ok ? 1 : 0, (unsigned int)cur.titleId, (unsigned int)cur.pngIcon.size());
                    if (ok) {
                        if (ioMeta.titleId == 0 && cur.titleId != 0) ioMeta.titleId = cur.titleId;
                        if (ioMeta.titleName[0] == 0 && cur.titleName[0] != 0) {
                            wcsncpy(ioMeta.titleName, cur.titleName, 127);
                            ioMeta.titleName[127] = 0;
                        }
                        if (!IsValidPngBytes(ioMeta.pngIcon, 65536) && IsValidPngBytes(cur.pngIcon, 65536)) {
                            ioMeta.pngIcon = cur.pngIcon;
                        }
                        if (IsValidPngBytes(cur.pngIcon, 65536)) {
                            TryAddPngCandidate(outCands, std::string("Exec [") + rootEnts[i].name + "]", cur.pngIcon);
                        }
                    }
                } else if (isNxe && rootEnts[i].size >= 16) {
                    size_t rSz = std::min<uint32_t>(rootEnts[i].size, 65536);
                    std::vector<uint8_t> chunk(rSz, 0), nxePng;
                    if (disc->ReadBytes((uint64_t)rootEnts[i].sector * SECTOR_SIZE, &chunk.front(), rSz) && ExtractPngFromNxeChunk(chunk, nxePng)) {
                        TryAddPngCandidate(outCands, std::string("NXEART [") + rootEnts[i].name + "]", nxePng);
                        if (!IsValidPngBytes(ioMeta.pngIcon, 65536)) ioMeta.pngIcon = nxePng;
                    }
                }
            }
        }
    }
    uint64_t totalBytesScanned = 0;
    const uint64_t MAX_SCAN_BYTES = 16ULL * 1024ULL * 1024ULL;
    std::vector<std::pair<uint32_t, uint32_t> > dq;
    dq.push_back(std::make_pair(rootSector, rootSize));
    int secondaryExecScanned = 0;
    for (size_t qi = 0; qi < dq.size() && qi < 512; ++qi) {
        std::vector<XisoDirEntry> ents;
        if (!ListXisoDirectory(disc, dq[qi].first, dq[qi].second, ents)) continue;
        for (size_t i = 0; i < ents.size(); ++i) {
            if (ents[i].isDir) {
                if (ents[i].size > 0) {
                    const char *dn = ents[i].name.c_str();
                    if (_stricmp(dn, "sound") != 0 && _stricmp(dn, "audio") != 0 && _stricmp(dn, "music") != 0 &&
                        _stricmp(dn, "video") != 0 && _stricmp(dn, "movies") != 0 && _stricmp(dn, "bik") != 0) {
                        dq.push_back(std::make_pair(ents[i].sector, ents[i].size));
                    }
                }
                continue;
            }
            if (ents[i].size == 0) continue;
            if (outCands.size() >= 12 || totalBytesScanned >= MAX_SCAN_BYTES) return;
            if ((i & 15) == 0) Sleep(1);
            size_t nlen = ents[i].name.size();
            bool isXex = (nlen >= 4 && _stricmp(ents[i].name.c_str() + nlen - 4, ".xex") == 0);
            bool isXbe = (nlen >= 4 && _stricmp(ents[i].name.c_str() + nlen - 4, ".xbe") == 0);
            bool isPng = (nlen >= 4 && _stricmp(ents[i].name.c_str() + nlen - 4, ".png") == 0);
            bool isDds = (nlen >= 4 && _stricmp(ents[i].name.c_str() + nlen - 4, ".dds") == 0);
            bool isXbx = (nlen >= 4 && _stricmp(ents[i].name.c_str() + nlen - 4, ".xbx") == 0);
            bool isImgExt = (nlen >= 4 && (_stricmp(ents[i].name.c_str() + nlen - 4, ".xpr") == 0 || _stricmp(ents[i].name.c_str() + nlen - 4, ".tga") == 0 || _stricmp(ents[i].name.c_str() + nlen - 4, ".bmp") == 0));
            bool isNxe = (_stricmp(ents[i].name.c_str(), "nxeart") == 0);

            if (isXex || isXbe) {
                bool isDefaultExec = (_stricmp(ents[i].name.c_str(), "default.xex") == 0 || _stricmp(ents[i].name.c_str(), "default.xbe") == 0);
                if (qi == 0 && isDefaultExec) continue; // Already parsed in root priority pass!
                // Priority pass already parsed root default.xex/default.xbe; cap secondary XEX/XBE full LZX scans
                // so multi-DLL titles like Assassin's Creed (25+ secondary .xex) don't decompress 100+ MB!
                if (!isDefaultExec && secondaryExecScanned >= 4) continue;
                if (isXex && !isDefaultExec && ents[i].size > 16U * 1024U * 1024U) continue;
                if (!isDefaultExec) secondaryExecScanned++;
                GameMeta cur;
                cur.Reset();
                bool ok = isXex
                    ? ParseXexMetadata(disc, ents[i].sector, ents[i].size, cur)
                    : ParseXbeMetadata(disc, ents[i].sector, ents[i].size, cur);
                if (ok) {
                    if (ioMeta.titleId == 0 && cur.titleId != 0) ioMeta.titleId = cur.titleId;
                    if (ioMeta.titleName[0] == 0 && cur.titleName[0] != 0) {
                        wcsncpy(ioMeta.titleName, cur.titleName, 127);
                        ioMeta.titleName[127] = 0;
                    }
                    if (!IsValidPngBytes(ioMeta.pngIcon, 65536) && IsValidPngBytes(cur.pngIcon, 65536)) {
                        ioMeta.pngIcon = cur.pngIcon;
                    }
                    if (IsValidPngBytes(cur.pngIcon, 65536)) {
                        TryAddPngCandidate(outCands, std::string("Exec [") + ents[i].name + "]", cur.pngIcon);
                    }
                }
                // Also scan executable buffer (up to 128 KB) for embedded PNG or DDS
                size_t probeSz = std::min<uint32_t>(ents[i].size, 131072);
                if (probeSz >= 64) {
                    std::vector<uint8_t> eb(probeSz, 0);
                    if (disc->ReadBytes((uint64_t)ents[i].sector * SECTOR_SIZE, &eb.front(), probeSz)) { totalBytesScanned += probeSz;
                        for (size_t off = 0; off + 16 <= probeSz; off += 1) {
                            if (eb[off] == 0x89 && eb[off + 1] == 0x50 && eb[off + 2] == 0x4E && eb[off + 3] == 0x47) {
                                uint32_t exLen = FindExactPngLength(&eb[off], (uint32_t)(probeSz - off));
                                if (exLen >= 16 && exLen <= 65536) {
                                    std::vector<uint8_t> embPng(eb.begin() + off, eb.begin() + off + exLen);
                                    TryAddPngCandidate(outCands, std::string("Exec PNG [") + ents[i].name + "]", embPng);
                                    if (!IsValidPngBytes(ioMeta.pngIcon, 65536)) ioMeta.pngIcon = embPng;
                                }
                            } else if (off + 128 + 64 * 64 * 4 <= probeSz && memcmp(&eb[off], "DDS ", 4) == 0) {
                                uint32_t w = RdLE32(&eb[off + 16]), hgt = RdLE32(&eb[off + 12]);
                                if (w == 64 && hgt == 64) {
                                    std::vector<uint8_t> ddsPng;
                                    EncodeBgra64ToPng(&eb[off + 128], ddsPng);
                                    if (IsValidPngBytes(ddsPng, 65536)) {
                                        TryAddPngCandidate(outCands, std::string("Exec DDS [") + ents[i].name + "]", ddsPng);
                                        if (!IsValidPngBytes(ioMeta.pngIcon, 65536)) ioMeta.pngIcon = ddsPng;
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
            } else if (isNxe && ents[i].size >= 16) {
                size_t rSz = std::min<uint32_t>(ents[i].size, 65536);
                std::vector<uint8_t> chunk(rSz, 0), nxePng;
                if (disc->ReadBytes((uint64_t)ents[i].sector * SECTOR_SIZE, &chunk.front(), rSz) && ExtractPngFromNxeChunk(chunk, nxePng)) {
                    uint32_t exLen = FindExactPngLength(&nxePng.front(), (uint32_t)nxePng.size());
                    if (exLen >= 16 && exLen <= 65536) nxePng.resize(exLen);
                    TryAddPngCandidate(outCands, std::string("NXEART [") + ents[i].name + "]", nxePng);
                    if (!IsValidPngBytes(ioMeta.pngIcon, 65536)) ioMeta.pngIcon = nxePng;
                }
            } else if ((isPng || isDds || isXbx || isImgExt) && ents[i].size >= 16 && ents[i].size <= 524288) {
                std::vector<uint8_t> raw((size_t)ents[i].size, 0);
                if (disc->ReadBytes((uint64_t)ents[i].sector * SECTOR_SIZE, &raw.front(), raw.size())) { totalBytesScanned += raw.size();
                    if (raw[0] == 0x89 && raw[1] == 0x50 && raw[2] == 0x4E && raw[3] == 0x47) {
                        uint32_t exLen = FindExactPngLength(&raw.front(), (uint32_t)raw.size());
                        if (exLen >= 16 && exLen <= 65536) {
                            std::vector<uint8_t> p(raw.begin(), raw.begin() + exLen);
                            TryAddPngCandidate(outCands, std::string("Asset PNG [") + ents[i].name + "]", p);
                            if (!IsValidPngBytes(ioMeta.pngIcon, 65536)) ioMeta.pngIcon = p;
                        }
                    } else if (raw.size() >= 128 && memcmp(&raw.front(), "DDS ", 4) == 0) {
                        uint32_t w = RdLE32(&raw[16]), hgt = RdLE32(&raw[12]);
                        if (w == 64 && hgt == 64 && raw.size() >= 128 + 64 * 64 * 4) {
                            std::vector<uint8_t> ddsPng;
                            EncodeBgra64ToPng(&raw[128], ddsPng);
                            if (IsValidPngBytes(ddsPng, 65536)) {
                                TryAddPngCandidate(outCands, std::string("Asset DDS [") + ents[i].name + "]", ddsPng);
                                if (!IsValidPngBytes(ioMeta.pngIcon, 65536)) ioMeta.pngIcon = ddsPng;
                            }
                        }
                    } else if (isXbx) {
                        std::vector<uint8_t> xbxPng;
                        if (ExtractImageFromXbxOrBuffer(&raw.front(), (uint32_t)raw.size(), xbxPng) && IsValidPngBytes(xbxPng, 65536)) {
                            TryAddPngCandidate(outCands, std::string("Asset XBX [") + ents[i].name + "]", xbxPng);
                            if (!IsValidPngBytes(ioMeta.pngIcon, 65536)) ioMeta.pngIcon = xbxPng;
                        }
                    } else {
                        std::vector<uint8_t> convPng;
                        FitPngTo16KB(&raw.front(), (uint32_t)raw.size(), convPng);
                        if (IsValidPngBytes(convPng, 65536)) {
                            TryAddPngCandidate(outCands, std::string("Asset Img [") + ents[i].name + "]", convPng);
                            if (!IsValidPngBytes(ioMeta.pngIcon, 65536)) ioMeta.pngIcon = convPng;
                        }
                    }
                }
            }
        }
    }
}
static void ScanGodDataMagicStream(GodDiscStream *disc, GameMeta &ioMeta, std::vector<IconCandidate> &cands, uint64_t maxScanBytes) {
    if (!disc) return;
    uint64_t totalRaw = disc->RawTotalBytes();
    if (totalRaw < 64) return;
    if (maxScanBytes > totalRaw) maxScanBytes = totalRaw;

    const uint32_t CHUNK = 131072U;
    const uint32_t OVERLAP = 16384U;
    std::vector<uint8_t> buf(CHUNK + OVERLAP, 0);
    uint32_t carry = 0;

    for (uint64_t off = 0; off < maxScanBytes && cands.size() < 6; off += CHUNK) {
        if ((off & 0xFFFFF) == 0) Sleep(1);
        uint32_t toRead = ((maxScanBytes - off) > CHUNK) ? CHUNK : (uint32_t)(maxScanBytes - off);
        if (!disc->ReadRawBytes(off, &buf[carry], toRead)) break;
        uint32_t avail = carry + toRead;
        uint64_t bufStartOff = off - carry;

        for (uint32_t p = 0; p + 32 <= avail && cands.size() < 6; p += 4) {
            if (bufStartOff + p >= totalRaw) break;
            if (memcmp(&buf[p], "XDBF", 4) == 0) {
                uint32_t entTblLen = RdBE32(&buf[p + 0x08]);
                uint32_t entCount  = RdBE32(&buf[p + 0x0C]);
                uint32_t freeLen   = RdBE32(&buf[p + 0x10]);
                if (entCount > 0 && entCount <= 4096 && entTblLen <= 4096 && freeLen <= 4096) {
                    uint32_t readLen = 262144U;
                    if (bufStartOff + p + readLen > totalRaw) readLen = (uint32_t)(totalRaw - (bufStartOff + p));
                    if (readLen >= 64) {
                        std::vector<uint8_t> xdbfBuf(readLen, 0);
                        if (disc->ReadRawBytes(bufStartOff + p, &xdbfBuf.front(), readLen)) {
                            wchar_t tName[128] = {0};
                            std::vector<uint8_t> xPng;
                            ScanBufferForXdbfTitle(&xdbfBuf.front(), readLen, tName, &xPng);
                            if (IsValidPngBytes(xPng, 32768)) {
                                TryAddPngCandidate(cands, "Data Magic [XDBF]", xPng);
                            }
                        }
                    }
                }
            } else if (memcmp(&buf[p], "XPR0", 4) == 0) {
                uint32_t xprSz = RdLE32(&buf[p + 4]);
                uint32_t hdrSz = RdLE32(&buf[p + 8]);
                if (xprSz >= 0x30 && xprSz <= 262144 && hdrSz >= 0x10 && hdrSz < xprSz && bufStartOff + p + xprSz <= totalRaw) {
                    std::vector<uint8_t> xprBuf(xprSz, 0);
                    if (disc->ReadRawBytes(bufStartOff + p, &xprBuf.front(), xprSz)) {
                        std::vector<uint8_t> xprPng;
                        if (ExtractImageFromXbxOrBuffer(&xprBuf.front(), xprSz, xprPng) && IsValidPngBytes(xprPng, 32768)) {
                            TryAddPngCandidate(cands, "Data Magic [XPR0]", xprPng);
                        }
                    }
                }
            } else if (buf[p] == 0x89 && buf[p + 1] == 0x50 && buf[p + 2] == 0x4E && buf[p + 3] == 0x47 &&
                       buf[p + 4] == 0x0D && buf[p + 5] == 0x0A && buf[p + 6] == 0x1A && buf[p + 7] == 0x0A && p + 24 <= avail) {
                if (memcmp(&buf[p + 12], "IHDR", 4) == 0) {
                    uint32_t pw = RdBE32(&buf[p + 16]);
                    uint32_t ph = RdBE32(&buf[p + 20]);
                    if (pw >= 32 && pw <= 256 && ph >= 32 && ph <= 256) {
                        uint32_t maxP = 65536U;
                        if (bufStartOff + p + maxP > totalRaw) maxP = (uint32_t)(totalRaw - (bufStartOff + p));
                        if (maxP >= 64) {
                            std::vector<uint8_t> pBuf(maxP, 0);
                            if (disc->ReadRawBytes(bufStartOff + p, &pBuf.front(), maxP)) {
                                uint32_t exLen = FindExactPngLength(&pBuf.front(), maxP);
                                if (exLen >= 64 && exLen <= 16384) {
                                    std::vector<uint8_t> direct(&pBuf.front(), &pBuf.front() + exLen);
                                    if (IsValidPngBytes(direct, 16384)) {
                                        TryAddPngCandidate(cands, "Data Magic [PNG]", direct);
                                    }
                                } else if (exLen > 16384 && exLen <= maxP) {
                                    std::vector<uint8_t> fitted;
                                    FitPngTo16KB(&pBuf.front(), exLen, fitted);
                                    if (IsValidPngBytes(fitted, 32768)) {
                                        TryAddPngCandidate(cands, "Data Magic [PNG]", fitted);
                                    }
                                }
                            }
                        }
                    }
                }
            } else if (memcmp(&buf[p], "DDS ", 4) == 0 && p + 24 <= avail && RdLE32(&buf[p + 4]) == 124) {
                uint32_t hgt = RdLE32(&buf[p + 12]);
                uint32_t wid = RdLE32(&buf[p + 16]);
                if ((wid == 64 || wid == 128) && hgt == wid && bufStartOff + p + 128 + wid * hgt * 4 <= totalRaw) {
                    std::vector<uint8_t> dBuf(128 + wid * hgt * 4, 0);
                    if (disc->ReadRawBytes(bufStartOff + p, &dBuf.front(), dBuf.size())) {
                        std::vector<uint8_t> ddsPng;
                        if (ExtractImageFromXbxOrBuffer(&dBuf.front(), (uint32_t)dBuf.size(), ddsPng) && IsValidPngBytes(ddsPng, 32768)) {
                            TryAddPngCandidate(cands, "Data Magic [DDS]", ddsPng);
                        }
                    }
                }
            }
        }
        carry = (avail > OVERLAP) ? OVERLAP : avail;
        if (carry > 0) memmove(&buf.front(), &buf[avail - carry], carry);
    }
}

static bool ReadGodHeaderFile(const char *hdrPath, std::vector<uint8_t> &liveV, GodLogCallback logFn = NULL);

static void ScanCustomUserIcons(uint32_t tid, std::vector<IconCandidate> &cands) {
    if (tid == 0) return;
    char tidHex[16];
    _snprintf(tidHex, sizeof(tidHex), "%08X", (unsigned int)tid);
    const char *dirs[] = { "game:\\icons", "Hdd1:\\icons", "Usb0:\\icons", "Usb1:\\icons" };
    for (int d = 0; d < 4; ++d) {
        if (GetFileAttributesA(dirs[d]) == INVALID_FILE_ATTRIBUTES) continue;
        std::string pat = std::string(dirs[d]) + "\\" + tidHex + "*";
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(pat.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (fd.nFileSizeHigh != 0 || fd.nFileSizeLow < 16 || fd.nFileSizeLow > 524288) continue;
            std::string fp = std::string(dirs[d]) + "\\" + fd.cFileName;
            FILE *f = fopen(fp.c_str(), "rb");
            if (!f) continue;
            std::vector<uint8_t> raw(fd.nFileSizeLow, 0);
            size_t rd = fread(&raw.front(), 1, raw.size(), f);
            fclose(f);
            if (rd < 16) continue;
            std::vector<uint8_t> fitPng;
            if (ExtractImageFromXbxOrBuffer(&raw.front(), (uint32_t)rd, fitPng) && IsValidPngBytes(fitPng, 65536)) {
                if (fitPng.size() > 16384) {
                    std::vector<uint8_t> smallPng;
                    FitPngTo16KB(&fitPng.front(), (uint32_t)fitPng.size(), smallPng);
                    if (IsValidPngBytes(smallPng, 16384)) fitPng = smallPng;
                }
                TryAddPngCandidate(cands, std::string("Custom Icon [") + fd.cFileName + "]", fitPng);
                LogPrintf("  [ICON FOUND] Custom Icon %s (%u bytes)\n", fp.c_str(), (unsigned int)fitPng.size());
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
}

int CollectGodIconCandidatesEx(const char *hdrPath, GodIconChoice *outChoices, int maxChoices, int forceSaveScan) {
    if (!hdrPath || !outChoices || maxChoices <= 0) return 0;
    std::vector<uint8_t> liveV;
    if (!ReadGodHeaderFile(hdrPath, liveV, LogPrintf)) return 0;
    uint8_t *live = &liveV.front();

    std::vector<IconCandidate> cands;
    GodDiscStream *disc = new GodDiscStream();
    uint32_t tid = RdBE32(live + 0x360);
    LogPrintf("  [ICON SCAN] Header TID=%08X (hdrSz=0x%X)\n", (unsigned int)tid, (unsigned int)liveV.size());
    ScanCustomUserIcons(tid, cands);
    if (disc->Open(hdrPath)) {
        LogPrintf("  [ICON SCAN] GOD data opened (%llu bytes)\n", (unsigned long long)disc->RawTotalBytes());
        std::vector<uint8_t> s32V(2048, 0);
        GameMeta tmpMeta; tmpMeta.Reset();
        if (disc->ReadBytes(32 * SECTOR_SIZE, &s32V.front(), 2048) && memcmp(&s32V.front(), "MICROSOFT*XBOX*MEDIA", 20) == 0) {
            uint32_t rootSec = Swap32(*(uint32_t *)(&s32V.front() + 20)), rootSz = Swap32(*(uint32_t *)(&s32V.front() + 24));
            LogPrintf("  [ICON SCAN] XISO rootSec=%u rootSz=%u\n", (unsigned int)rootSec, (unsigned int)rootSz);
            ExtractAllDiscAndExecIcons(disc, rootSec, rootSz, tmpMeta, cands);
            if (IsValidPngBytes(tmpMeta.pngIcon, 65536)) TryAddPngCandidate(cands, "Executable Icon", tmpMeta.pngIcon);
            if (tmpMeta.titleId != 0) tid = tmpMeta.titleId;
            LogPrintf("  [ICON SCAN] After XISO scan: %u candidates (TID=%08X)\n", (unsigned int)cands.size(), (unsigned int)tid);
        } else {
            LogPrintf("  [ICON SCAN] XISO descriptor not found at sector 32\n");
        }
        if (cands.empty()) {
            LogPrintf("  [ICON SCAN] Running 64MB magic-number fallback scan...\n");
            ScanGodDataMagicStream(disc, tmpMeta, cands, 64ULL * 1024ULL * 1024ULL);
            LogPrintf("  [ICON SCAN] After magic scan: %u candidates\n", (unsigned int)cands.size());
        }
    } else {
        LogPrintf("  [ICON SCAN] Failed to open GOD .data files\n");
    }
    delete disc;
    LogPrintf("  [SCAN STEP] SaveScan (force=%d, cands=%u)\n", forceSaveScan, (unsigned int)cands.size());
    ScanSaveDataForIcons(tid, cands);
    // Always pin Current Header PNG & Backed-Up Header PNG(s) at the top for comparison/confirmation
    // regardless of deduplication against extracted disc/save candidates!
    std::vector<IconCandidate> pinned;
    uint32_t exH1 = FindExactPngLength(live + 0x171A, 0x5712 - 0x171A);
    if (exH1 == 0) {
        uint32_t rawH1 = RdBE32(live + 0x1712);
        if (rawH1 >= 16 && rawH1 <= (0x5712 - 0x171A)) exH1 = rawH1;
    }
    std::vector<uint8_t> curPng1;
    if (exH1 >= 16 && (size_t)0x171A + exH1 <= 0x5712) {
        curPng1.assign(live + 0x171A, live + 0x171A + exH1);
        if (IsValidPngBytes(curPng1, 65536)) {
            IconCandidate ic;
            ic.label = "Current Header PNG";
            ic.png = curPng1;
            pinned.push_back(ic);
        }
    }
    uint32_t exH2 = FindExactPngLength(live + 0x571A, (uint32_t)(liveV.size() - 0x571A));
    if (exH2 == 0) {
        uint32_t rawH2 = RdBE32(live + 0x5712);
        if (rawH2 >= 16 && rawH2 <= (liveV.size() - 0x571A)) exH2 = rawH2;
    }
    if (exH2 >= 16 && (size_t)0x571A + exH2 <= liveV.size()) {
        std::vector<uint8_t> curPng2(live + 0x571A, live + 0x571A + exH2);
        if (IsValidPngBytes(curPng2, 65536) && (curPng1.empty() || curPng2 != curPng1)) {
            IconCandidate ic;
            ic.label = "Current Header PNG #2";
            ic.png = curPng2;
            pinned.push_back(ic);
        }
    }
    // Always check game:\header_backups\<TID>_*.bak and pin any backed-up header PNG(s)
    if (tid != 0) {
        char bakPat[128];
        _snprintf(bakPat, sizeof(bakPat), "game:\\header_backups\\%08X_*.bak", (unsigned int)tid);
        WIN32_FIND_DATAA bfd;
        HANDLE bhf = FindFirstFileA(bakPat, &bfd);
        if (bhf != INVALID_HANDLE_VALUE) {
            int bakIdx = 0;
            do {
                if (bfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                std::string bp = std::string("game:\\header_backups\\") + bfd.cFileName;
                HANDLE bf = CreateFileA(bp.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                if (bf != INVALID_HANDLE_VALUE) {
                    LARGE_INTEGER bsz;
                    if (GetFileSizeEx(bf, &bsz) && bsz.QuadPart >= 0xA000 && bsz.QuadPart <= 0xC000) {
                        std::vector<uint8_t> bbuf((size_t)bsz.QuadPart, 0);
                        DWORD brd = 0;
                        if (ReadFile(bf, &bbuf.front(), (DWORD)bbuf.size(), &brd, NULL) && brd == (DWORD)bbuf.size()) {
                            size_t hdrOff = (bbuf.size() >= 8 && memcmp(&bbuf[0], "OMNIBAK1", 8) == 0) ? 8 : 0;
                            if (bbuf.size() >= hdrOff + 0x5712) {
                                const uint8_t *blive = &bbuf[hdrOff];
                                uint32_t bLen = FindExactPngLength(blive + 0x171A, 0x5712 - 0x171A);
                                if (bLen == 0) {
                                    uint32_t rawB = RdBE32(blive + 0x1712);
                                    if (rawB >= 16 && rawB <= (0x5712 - 0x171A)) bLen = rawB;
                                }
                                if (bLen >= 16 && (size_t)0x171A + bLen <= 0x5712) {
                                    std::vector<uint8_t> bPng(blive + 0x171A, blive + 0x171A + bLen);
                                    if (IsValidPngBytes(bPng, 65536)) {
                                        bakIdx++;
                                        IconCandidate ic;
                                        char blbl[64];
                                        if (bakIdx == 1) _snprintf(blbl, sizeof(blbl), "Backed-Up Header PNG");
                                        else _snprintf(blbl, sizeof(blbl), "Backed-Up Header PNG #%d", bakIdx);
                                        ic.label = blbl;
                                        ic.png = bPng;
                                        pinned.push_back(ic);
                                    }
                                }
                            }
                        }
                    }
                    CloseHandle(bf);
                }
            } while (FindNextFileA(bhf, &bfd) && bakIdx < 4);
            FindClose(bhf);
        }
    }
    if (!pinned.empty()) {
        cands.insert(cands.begin(), pinned.begin(), pinned.end());
    }
    int cnt = (int)std::min<size_t>((size_t)maxChoices, cands.size());
    for (int i = 0; i < cnt; ++i) {
        memset(&outChoices[i], 0, sizeof(GodIconChoice));
        _snprintf(outChoices[i].label, sizeof(outChoices[i].label) - 1, "%s", cands[i].label.c_str());
        size_t copySz = std::min<size_t>(sizeof(outChoices[i].png), cands[i].png.size());
        if (!cands[i].png.empty() && copySz > 0) memcpy(outChoices[i].png, &cands[i].png.front(), copySz);
        outChoices[i].pngLen = (unsigned int)copySz;
    }
    return cnt;
}
int ClearGodStorageIcon(const char *hdrPath, GodLogCallback logFn) {
    if (!hdrPath) return 1;
    HANDLE h = CreateFileA(hdrPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { if (logFn) logFn("  Error: Cannot open %s\n", hdrPath); return 1; }
    LARGE_INTEGER fsz;
    if (!GetFileSizeEx(h, &fsz) || fsz.QuadPart != 0xB000) { CloseHandle(h); return 1; }
    std::vector<uint8_t> liveV(0xB000, 0);
    uint8_t *live = &liveV.front();
    DWORD rb = 0;
    if (!ReadFile(h, live, 0xB000, &rb, NULL) || rb != 0xB000) { CloseHandle(h); return 1; }
    CloseHandle(h);
    if (memcmp(live, "LIVE", 4) != 0 && memcmp(live, "CON ", 4) != 0 && memcmp(live, "PIRS", 4) != 0) return 1;

    memset(live + 0x1712, 0, 0x5712 - 0x1712);
    memset(live + 0x5712, 0, 0xB000 - 0x5712);

    uint8_t hdrHash[20];
    ComputeSha1(live + 0x344, 0xB000 - 0x344, hdrHash);
    memcpy(live + 0x32C, hdrHash, 20);

    HANDLE hOut = CreateFileA(hdrPath, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hOut == INVALID_HANDLE_VALUE) { if (logFn) logFn("  Error: Cannot write %s\n", hdrPath); return 1; }
    DWORD hw = 0;
    BOOL okW = WriteFile(hOut, live, 0xB000, &hw, NULL);
    CloseHandle(hOut);
    if (!okW || hw != 0xB000) return 1;
    if (logFn) logFn("  Cleared embedded header icon data and updated SHA-1 (0x32C).\n");
    return 0;
}
int PatchGodStorageIconEx(const char *hdrPath, const char *overrideTitle, GodLogCallback logFn) { return PatchGodStorageIconWithOptions(hdrPath, overrideTitle, NULL, 0, logFn); }
static void ResolveAndWriteGodIconAndHash(
    uint8_t *live,
    size_t liveSize,
    std::vector<uint8_t> &nxeIconChunk,
    GameMeta &meta,
    const unsigned char *chosenPng,
    unsigned int chosenPngLen,
    bool allowExistingHdrCand,
    GodLogCallback logFn
) {
    if (!live || liveSize < 0xB000) return;
    if (chosenPng && chosenPngLen >= 16) {
        std::vector<uint8_t> picked;
        FitPngTo16KB(chosenPng, chosenPngLen, picked);
        if (!IsValidPngBytes(picked, 65536) && chosenPngLen <= 65536) {
            picked.assign(chosenPng, chosenPng + chosenPngLen);
        }
        if (IsValidPngBytes(picked, 65536)) {
            meta.pngIcon = picked;
            nxeIconChunk.clear();
        }
    } else {
        std::vector<IconCandidate> cands;
        std::vector<uint8_t> exPng;
        if (!nxeIconChunk.empty() && ExtractPngFromNxeChunk(nxeIconChunk, exPng)) {
            TryAddPngCandidate(cands, "Disc NXEART PNG", exPng);
        }
        if (IsValidPngBytes(meta.pngIcon, 65536)) {
            TryAddPngCandidate(cands, "Disc/XEX/DDS Icon", meta.pngIcon);
        }
        if (allowExistingHdrCand && liveSize >= 0x171A + 16) {
            uint32_t curLen = RdBE32(live + 0x1712);
            if (curLen >= 16 && curLen <= 65536 && (size_t)0x171A + curLen <= 0x5712) {
                std::vector<uint8_t> curHdrPng(live + 0x171A, live + 0x171A + curLen);
                TryAddPngCandidate(cands, "Existing Header Icon", curHdrPng);
            }
        }
        if (IsValidPngBytes(meta.pngIcon, 65536)) { TryAddPngCandidate(cands, "Disc/Exec Icon", meta.pngIcon); }
        if (cands.empty() && allowExistingHdrCand) { uint32_t tidScan = meta.titleId ? meta.titleId : RdBE32(live + 0x360); ScanSaveDataForIcons(tidScan, cands); }
        if (!cands.empty()) {
            meta.pngIcon = cands[0].png;
            nxeIconChunk.clear();
            if (logFn) logFn("  Selected icon source: %s\n", cands[0].label.c_str());
        }
    }
    std::vector<uint8_t> finalPng;
    bool hadPrePng = (!nxeIconChunk.empty() || IsValidPngBytes(meta.pngIcon, 65536));
    WriteDualHeaderPngs(live, nxeIconChunk, meta, finalPng);
    if (logFn) {
        logFn("  Icon write: %s (%u bytes)\n", hadPrePng ? "extracted/candidate PNG" : "fallback tile", (unsigned int)finalPng.size());
    }
    uint8_t hdrHash[20];
    ComputeSha1(live + 0x344, 0xB000 - 0x344, hdrHash);
    memcpy(live + 0x32C, hdrHash, 20);
}
int PatchGodStorageIconWithOptions(const char *hdrPath, const char *overrideTitle, const unsigned char *chosenPng, unsigned int chosenPngLen, GodLogCallback logFn) {
    HANDLE h = CreateFileA(hdrPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { if (logFn) logFn("  Error: Cannot open %s\n", hdrPath); return 1; }
    LARGE_INTEGER fsz;
    if (!GetFileSizeEx(h, &fsz) || fsz.QuadPart != 0xB000) { CloseHandle(h); return 1; }
    std::vector<uint8_t> liveV(0xB000, 0);
    uint8_t *live = &liveV.front();
    DWORD rb = 0;
    if (!ReadFile(h, live, 0xB000, &rb, NULL) || rb != 0xB000) { CloseHandle(h); return 1; }
    CloseHandle(h);
    if (memcmp(live, "LIVE", 4) != 0 && memcmp(live, "CON ", 4) != 0 && memcmp(live, "PIRS", 4) != 0) return 1;

    GodDiscStream *disc = new GodDiscStream();
    if (!disc->Open(hdrPath)) { delete disc; if (logFn) logFn("  Error: Cannot open .data for %s\n", hdrPath); return 1; }
    std::vector<uint8_t> s32V(2048, 0);
    uint8_t *s32 = &s32V.front();
    if (!disc->ReadBytes(32 * SECTOR_SIZE, s32, 2048) || memcmp(s32, "MICROSOFT*XBOX*MEDIA", 20) != 0) { delete disc; if (logFn) logFn("  Error: Missing XISO header in .data\n"); return 1; }
    uint32_t rootSector = Swap32(*(uint32_t *)(s32 + 20)), rootSize = Swap32(*(uint32_t *)(s32 + 24));
    std::vector<XisoDirEntry> rootEntries;
    ListXisoDirectory(disc, rootSector, rootSize, rootEntries);

    bool isXbe = false;
    const XisoDirEntry *execEntry = NULL;
    const XisoDirEntry *nxeEntry = NULL;
    for (size_t i = 0; i < rootEntries.size(); ++i) {
        if (!rootEntries[i].isDir && _stricmp(rootEntries[i].name.c_str(), "default.xex") == 0) { execEntry = &rootEntries[i]; isXbe = false; }
        else if (!rootEntries[i].isDir && _stricmp(rootEntries[i].name.c_str(), "default.xbe") == 0) { execEntry = &rootEntries[i]; isXbe = true; }
        else if (!rootEntries[i].isDir && _stricmp(rootEntries[i].name.c_str(), "nxeart") == 0) { nxeEntry = &rootEntries[i]; }
    }

    GameMeta meta;
    meta.titleId = 0; meta.platform = 0; meta.execType = 0; meta.discNum = 1; meta.totalDiscs = 1;
    memset(meta.mediaId, 0, sizeof(meta.mediaId));
    memset(meta.titleName, 0, sizeof(meta.titleName));
    if (execEntry) {
        if (isXbe) ParseXbeMetadata(disc, execEntry->sector, execEntry->size, meta);
        else ParseXexMetadata(disc, execEntry->sector, execEntry->size, meta);
    }
    if (meta.titleId == 0) meta.titleId = RdBE32(live + 0x360);

    std::vector<uint8_t> nxeIconChunk;
    ExtractIconFromDiscAssets(disc, rootSector, rootSize, nxeIconChunk, meta.pngIcon);
    if (nxeEntry && nxeEntry->size >= 0x8008) {
        std::vector<uint8_t> nxeBuf(0x8008, 0);
        uint8_t *np = &nxeBuf.front();
        if (disc->ReadBytes((uint64_t)nxeEntry->sector * SECTOR_SIZE, np, 0x8008)) {
            uint32_t sz1 = RdBE32(np), sz2 = RdBE32(np + 4);
            if (sz1 > 8 && sz1 <= 16384 && sz2 <= 16384 && *(np + 8) == 0x89 && *(np + 9) == 0x50) nxeIconChunk = nxeBuf;
            if (meta.titleName[0] == 0 && nxeEntry->size >= 0x8208) {
                std::vector<uint8_t> nxeTail(0x200, 0);
                if (disc->ReadBytes((uint64_t)nxeEntry->sector * SECTOR_SIZE + 0x8008, &nxeTail.front(), 0x200)) {
                    for (int k = 0; k < 127; ++k) {
                        uint16_t ch = ((uint16_t)nxeTail[k * 2] << 8) | (uint16_t)nxeTail[k * 2 + 1];
                        if (ch == 0) break;
                        meta.titleName[k] = (wchar_t)ch;
                    }
                }
            }
        }
    }
    std::string liveTitle;
    for (int k = 0; k < 63; ++k) {
        uint16_t c = RdBE16(live + 0x411 + k * 2);
        if (!c) break;
        liveTitle += (c >= 32 && c < 127) ? (char)c : '?';
    }
    if (overrideTitle && overrideTitle[0]) {
        for (int k = 0; k < 127 && overrideTitle[k]; ++k) { meta.titleName[k] = (wchar_t)(unsigned char)overrideTitle[k]; meta.titleName[k + 1] = 0; }
    } else if (const char *dbName = LookupTitleById(meta.titleId)) {
        for (int k = 0; k < 127 && dbName[k]; ++k) { meta.titleName[k] = (wchar_t)(unsigned char)dbName[k]; meta.titleName[k + 1] = 0; }
    } else if (meta.titleName[0]) {
        ApplyNormalizedTitleToWchar(std::string(meta.titleName, meta.titleName + wcslen(meta.titleName)), meta.titleName, 128);
    }
    bool hasRealTitle = IsValidTitleCandidate(meta.titleName) || (!liveTitle.empty() && _strnicmp(liveTitle.c_str(), "Xbox_Game", 9) != 0 && _stricmp(liveTitle.c_str(), "Unknown Game") != 0);
    bool hasRealIcon = (!nxeIconChunk.empty() || IsValidPngBytes(meta.pngIcon, 32768));
    if (IsValidTitleCandidate(meta.titleName)) {
        memset(live + 0x411, 0, 0x900);
        memset(live + 0x1691, 0, 0x80);
        char titleAscii[64] = {0};
        for (int k = 0; k < 63 && meta.titleName[k]; ++k) {
            uint16_t ch = (uint16_t)meta.titleName[k];
            if (ch < 0x20 || ch > 0x7E) ch = (uint16_t)' ';
            titleAscii[k] = (char)ch;
            live[0x411 + k * 2] = (uint8_t)(ch >> 8); live[0x411 + k * 2 + 1] = (uint8_t)(ch & 0xFF);
            live[0x1691 + k * 2] = (uint8_t)(ch >> 8); live[0x1691 + k * 2 + 1] = (uint8_t)(ch & 0xFF);
        }
        if (logFn) logFn("  Title write: %s\n", titleAscii);
    }
    if (!isXbe && meta.discNum >= 1 && meta.totalDiscs >= meta.discNum) {
        if (live[0x366] != meta.discNum || live[0x367] != meta.totalDiscs) {
            if (logFn) logFn("  Disc info corrected: %u/%u -> %u/%u\n", (unsigned int)live[0x366], (unsigned int)live[0x367], (unsigned int)meta.discNum, (unsigned int)meta.totalDiscs);
            live[0x366] = meta.discNum;
            live[0x367] = meta.totalDiscs;
        }
    }
    ResolveAndWriteGodIconAndHash(live, liveV.size(), nxeIconChunk, meta, chosenPng, chosenPngLen, true, logFn);
    if (disc) { delete disc; disc = NULL; }
    HANDLE hOut = CreateFileA(hdrPath, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hOut == INVALID_HANDLE_VALUE) { if (logFn) logFn("  Error: Cannot open %s for write\n", hdrPath); return 1; }
    DWORD hw = 0;
    BOOL okW = WriteFile(hOut, live, 0xB000, &hw, NULL);
    CloseHandle(hOut);
    if (!okW || hw != 0xB000) { if (logFn) logFn("  Error: Short write on %s (%lu bytes)\n", hdrPath, (unsigned long)hw); return 1; }
    if (logFn) logFn("  Patched NXE Storage title & icon cleanly.\n");
    return 0;
}

static bool ReadGodHeaderFile(const char *hdrPath, std::vector<uint8_t> &liveV, GodLogCallback logFn) {
    if (!hdrPath) {
        if (logFn) logFn("  [HDR ERR] ReadGodHeaderFile: hdrPath is NULL\n");
        return false;
    }
    HANDLE h = CreateFileA(hdrPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        if (logFn) logFn("  [HDR ERR] CreateFileA(READ) failed on '%s' (err=%lu)\n", hdrPath, (unsigned long)GetLastError());
        return false;
    }
    LARGE_INTEGER fsz;
    if (!GetFileSizeEx(h, &fsz) || (fsz.QuadPart != 0xB000 && fsz.QuadPart != 0xA000)) {
        if (logFn) logFn("  [HDR ERR] Unexpected GOD header size on '%s': %llu bytes (expected 0xA000 or 0xB000)\n", hdrPath, (unsigned long long)fsz.QuadPart);
        CloseHandle(h);
        return false;
    }
    DWORD expectedSz = (DWORD)fsz.QuadPart;
    liveV.assign(expectedSz, 0);
    DWORD rb = 0;
    BOOL ok = ReadFile(h, &liveV.front(), expectedSz, &rb, NULL);
    DWORD rdErr = ok ? 0 : GetLastError();
    CloseHandle(h);
    if (!ok || rb != expectedSz) {
        if (logFn) logFn("  [HDR ERR] ReadFile failed on '%s': ok=%d read=%lu expected=%lu (err=%lu)\n", hdrPath, (int)ok, (unsigned long)rb, (unsigned long)expectedSz, (unsigned long)rdErr);
        return false;
    }
    if (memcmp(&liveV.front(), "LIVE", 4) != 0 && memcmp(&liveV.front(), "CON ", 4) != 0 && memcmp(&liveV.front(), "PIRS", 4) != 0) {
        if (logFn) logFn("  [HDR ERR] Invalid STFS magic on '%s': %02X %02X %02X %02X\n", hdrPath, liveV[0], liveV[1], liveV[2], liveV[3]);
        return false;
    }
    return true;
}

static bool RehashAndWriteGodHeaderFile(const char *hdrPath, std::vector<uint8_t> &liveV, GodLogCallback logFn = NULL) {
    if (!hdrPath || (liveV.size() != 0xB000 && liveV.size() != 0xA000)) {
        if (logFn) logFn("  [HDR ERR] RehashAndWriteGodHeaderFile: invalid path or size=%u\n", (unsigned int)liveV.size());
        return false;
    }
    DWORD hdrSz = (DWORD)liveV.size();
    uint8_t *live = &liveV.front();
    uint8_t hdrHash[20];
    ComputeSha1(live + 0x344, hdrSz - 0x344, hdrHash);
    memcpy(live + 0x32C, hdrHash, 20);
    HANDLE hOut = CreateFileA(hdrPath, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hOut == INVALID_HANDLE_VALUE) {
        if (logFn) logFn("  [HDR ERR] CreateFileA(WRITE) failed on '%s' (err=%lu)\n", hdrPath, (unsigned long)GetLastError());
        return false;
    }
    DWORD hw = 0;
    BOOL ok = WriteFile(hOut, live, hdrSz, &hw, NULL);
    DWORD wrErr = ok ? 0 : GetLastError();
    CloseHandle(hOut);
    if (!ok || hw != hdrSz) {
        if (logFn) logFn("  [HDR ERR] WriteFile failed on '%s': ok=%d wrote=%lu expected=%lu (err=%lu)\n", hdrPath, (int)ok, (unsigned long)hw, (unsigned long)hdrSz, (unsigned long)wrErr);
        return false;
    }
    return true;
}

static std::string BuildHeaderBackupPath(const char *hdrPath, uint32_t tid) {
    std::string p = hdrPath ? std::string(hdrPath) : std::string();
    size_t sl = p.find_last_of("\\/");
    std::string fname = (sl != std::string::npos) ? p.substr(sl + 1) : p;
    char buf[320] = {0};
    // FATX max filename is 42 chars: "%08X_" (9) + fname + ".bak" (4) => fname <= 29 fits directly.
    // For longer GOD filenames (e.g. 32+ char hex), use "%08X_%.20s_%08X.bak" (exact 42 chars, collision-free).
    if (fname.size() <= 29) {
        _snprintf(buf, sizeof(buf) - 1, "game:\\header_backups\\%08X_%s.bak", (unsigned int)tid, fname.c_str());
    } else {
        uint32_t fnv = 2166136261U;
        for (size_t i = 0; i < fname.size(); ++i) { fnv ^= (uint8_t)fname[i]; fnv *= 16777619U; }
        _snprintf(buf, sizeof(buf) - 1, "game:\\header_backups\\%08X_%.20s_%08X.bak", (unsigned int)tid, fname.c_str(), (unsigned int)fnv);
    }
    return std::string(buf);
}

static bool ReadGodExecMetaQuick(const char *hdrPath, GameMeta &outMeta, bool &outIsXbe, std::string &outExecName) {
    outMeta.Reset();
    outIsXbe = false;
    outExecName.clear();
    GodDiscStream *disc = new GodDiscStream();
    if (!disc->Open(hdrPath)) { delete disc; return false; }
    std::vector<uint8_t> s32V(2048, 0);
    if (!disc->ReadBytes(32 * SECTOR_SIZE, &s32V.front(), 2048) || memcmp(&s32V.front(), "MICROSOFT*XBOX*MEDIA", 20) != 0) {
        delete disc;
        return false;
    }
    uint32_t rootSec = Swap32(*(uint32_t *)(&s32V.front() + 20)), rootSz = Swap32(*(uint32_t *)(&s32V.front() + 24));
    std::vector<XisoDirEntry> ents;
    ListXisoDirectory(disc, rootSec, rootSz, ents);
    const XisoDirEntry *ex = NULL;
    for (size_t i = 0; i < ents.size(); ++i) {
        if (!ents[i].isDir && _stricmp(ents[i].name.c_str(), "default.xex") == 0) { ex = &ents[i]; outIsXbe = false; outExecName = ents[i].name; break; }
        if (!ents[i].isDir && _stricmp(ents[i].name.c_str(), "default.xbe") == 0) { ex = &ents[i]; outIsXbe = true; outExecName = ents[i].name; break; }
    }
    bool ok = false;
    if (ex) {
        ok = outIsXbe ? ParseXbeMetadata(disc, ex->sector, ex->size, outMeta) : ParseXexMetadata(disc, ex->sector, ex->size, outMeta);
    }
    delete disc;
    return ok;
}

int InspectGodHeader(const char *hdrPath, GodHeaderAuditInfo *outInfo) {
    if (!hdrPath || !outInfo) return 1;
    memset(outInfo, 0, sizeof(GodHeaderAuditInfo));
    std::vector<uint8_t> liveV;
    if (!ReadGodHeaderFile(hdrPath, liveV)) return 1;
    const uint8_t *live = &liveV.front();

    memcpy(outInfo->magic, live, 4);
    outInfo->magic[4] = '\0';
    outInfo->contentType = RdBE32(live + 0x344);
    outInfo->mediaId = RdBE32(live + 0x354);
    outInfo->titleId = RdBE32(live + 0x360);
    outInfo->discNum = live[0x366];
    outInfo->totalDiscs = live[0x367];
    outInfo->icon1Size = RdBE32(live + 0x1712);
    outInfo->icon2Size = RdBE32(live + 0x5712);
    outInfo->partCountHeader = RdBE32(live + 0x39D);

    for (int k = 0; k < 63; ++k) {
        uint16_t c = RdBE16(live + 0x411 + k * 2);
        if (!c) break;
        outInfo->displayName[k] = (c >= 32 && c < 127) ? (char)c : '?';
    }
    for (int k = 0; k < 63; ++k) {
        uint16_t c = RdBE16(live + 0x1691 + k * 2);
        if (!c) break;
        outInfo->titleName[k] = (c >= 32 && c < 127) ? (char)c : '?';
    }

    uint8_t calcSha[20];
    ComputeSha1(live + 0x344, (unsigned int)(liveV.size() - 0x344), calcSha);
    outInfo->sha1Valid = (memcmp(calcSha, live + 0x32C, 20) == 0) ? 1 : 0;

    bool licOk = (memcmp(live, "LIVE", 4) == 0);
    for (int b = 0; b < 8 && licOk; ++b) {
        if (live[0x22C + b] != 0xFF || live[0x23C + b] != 0xFF) licOk = false;
    }
    outInfo->licenseUnlocked = licOk ? 1 : 0;

    std::string dataDir = std::string(hdrPath) + ".data";
    for (unsigned int p = 0; p < 64; ++p) {
        char pb[512] = {0};
        _snprintf(pb, sizeof(pb) - 1, "%s\\Data%04u", dataDir.c_str(), p);
        if (GetFileAttributesA(pb) == INVALID_FILE_ATTRIBUTES) break;
        outInfo->partCountFound++;
        if (p == 0) {
            HANDLE hp = CreateFileA(pb, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (hp != INVALID_HANDLE_VALUE) {
                uint8_t mht[4096];
                DWORD mrd = 0;
                if (ReadFile(hp, mht, 4096, &mrd, NULL) && mrd == 4096) {
                    uint8_t mhtHash[20];
                    ComputeSha1(mht, 4096, mhtHash);
                    outInfo->topHashValid = (memcmp(mhtHash, live + 0x37D, 20) == 0) ? 1 : 0;
                }
                CloseHandle(hp);
            }
        }
    }

    std::string bakP = BuildHeaderBackupPath(hdrPath, outInfo->titleId);
    outInfo->hasBackup = (GetFileAttributesA(bakP.c_str()) != INVALID_FILE_ATTRIBUTES) ? 1 : 0;

    GameMeta em;
    bool isXbe = false;
    std::string exName;
    if (ReadGodExecMetaQuick(hdrPath, em, isXbe, exName)) {
        outInfo->execFound = 1;
        outInfo->execIsXbe = isXbe ? 1 : 0;
        _snprintf(outInfo->execName, sizeof(outInfo->execName) - 1, "%s", exName.c_str());
        outInfo->execTitleId = em.titleId;
        outInfo->execMediaId = *(uint32_t *)em.mediaId;
        outInfo->execDiscNum = em.discNum;
        outInfo->execTotalDiscs = em.totalDiscs;
    }
    return 0;
}

int PatchGodTitleOnly(const char *hdrPath, const char *newTitle, int applyToSiblingDiscs, GodLogCallback logFn) {
    if (!hdrPath || !newTitle || !newTitle[0]) return 1;
    wchar_t normW[128] = {0};
    ApplyNormalizedTitleToWchar(newTitle, normW, 128);
    if (normW[0] == 0) return 1;

    std::vector<std::string> targets;
    targets.push_back(std::string(hdrPath));
    if (applyToSiblingDiscs) {
        std::string p(hdrPath);
        size_t sl = p.find_last_of("\\/");
        if (sl != std::string::npos) {
            std::string dir = p.substr(0, sl + 1);
            WIN32_FIND_DATAA fd;
            HANDLE hf = FindFirstFileA((dir + "*").c_str(), &fd);
            if (hf != INVALID_HANDLE_VALUE) {
                do {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    if (fd.nFileSizeHigh == 0 && fd.nFileSizeLow == 0xB000) {
                        std::string fp = dir + fd.cFileName;
                        if (_stricmp(fp.c_str(), hdrPath) != 0) targets.push_back(fp);
                    }
                } while (FindNextFileA(hf, &fd));
                FindClose(hf);
            }
        }
    }

    int patched = 0;
    for (size_t i = 0; i < targets.size(); ++i) {
        std::vector<uint8_t> liveV;
        if (!ReadGodHeaderFile(targets[i].c_str(), liveV)) continue;
        uint8_t *live = &liveV.front();
        memset(live + 0x411, 0, 0x900);
        memset(live + 0x1691, 0, 0x80);
        for (int k = 0; k < 63 && normW[k]; ++k) {
            uint16_t ch = (uint16_t)normW[k];
            if (ch < 0x20 || ch > 0x7E) ch = (uint16_t)' ';
            live[0x411 + k * 2] = (uint8_t)(ch >> 8); live[0x411 + k * 2 + 1] = (uint8_t)(ch & 0xFF);
            live[0x1691 + k * 2] = (uint8_t)(ch >> 8); live[0x1691 + k * 2 + 1] = (uint8_t)(ch & 0xFF);
        }
        if (RehashAndWriteGodHeaderFile(targets[i].c_str(), liveV)) patched++;
    }
    if (logFn) logFn("  Updated title on %d header(s) and rehashed SHA-1 (0x32C).\n", patched);
    return patched > 0 ? 0 : 1;
}

int PatchGodIconOnly(const char *hdrPath, const unsigned char *pngBytes, unsigned int pngLen, GodLogCallback logFn) {
    if (!hdrPath || !pngBytes || pngLen < 16) return 1;
    std::vector<uint8_t> liveV;
    if (!ReadGodHeaderFile(hdrPath, liveV)) return 1;
    std::vector<uint8_t> fitted;
    FitPngTo16KB(pngBytes, pngLen, fitted);
    if (!IsValidPngBytes(fitted, 16376)) {
        if (pngLen <= 16376) fitted.assign(pngBytes, pngBytes + pngLen);
    }
    if (!IsValidPngBytes(fitted, 16376)) return 1;
    uint8_t *live = &liveV.front();
    uint32_t pLen = (uint32_t)fitted.size();
    memset(live + 0x1712, 0, 0x5712 - 0x1712);
    memset(live + 0x5712, 0, 0xB000 - 0x5712);
    WriteBE32(live + 0x1712, pLen);
    WriteBE32(live + 0x1716, pLen);
    WriteBE32(live + 0x5712, pLen);
    WriteBE32(live + 0x5716, pLen);
    memcpy(live + 0x171A, &fitted.front(), pLen);
    memcpy(live + 0x571A, &fitted.front(), pLen);
    if (!RehashAndWriteGodHeaderFile(hdrPath, liveV)) return 1;
    if (logFn) logFn("  Patched icon (%u bytes) and rehashed SHA-1 (0x32C).\n", (unsigned int)pLen);
    return 0;
}

int PatchGodDiscInfo(const char *hdrPath, int discNum, int totalDiscs, GodLogCallback logFn) {
    if (!hdrPath) return 1;
    std::vector<uint8_t> liveV;
    if (!ReadGodHeaderFile(hdrPath, liveV, logFn)) return 1;
    int newDisc = discNum, newTotal = totalDiscs;
    if (newDisc <= 0 || newTotal <= 0) {
        GameMeta em;
        bool isXbe = false;
        std::string exName;
        if (!ReadGodExecMetaQuick(hdrPath, em, isXbe, exName)) {
            if (logFn) logFn("  [DISC ERR] Could not read executable metadata from '%s'\n", hdrPath);
            return 1;
        }
        newDisc = em.discNum > 0 ? em.discNum : 1;
        newTotal = em.totalDiscs >= newDisc ? em.totalDiscs : newDisc;
    }
    if (newTotal < newDisc) newTotal = newDisc;
    uint8_t *live = &liveV.front();
    unsigned int oldD = live[0x366], oldT = live[0x367];
    live[0x366] = (uint8_t)newDisc;
    live[0x367] = (uint8_t)newTotal;
    if (!RehashAndWriteGodHeaderFile(hdrPath, liveV, logFn)) return 1;
    if (logFn) logFn("  Disc info updated: %u/%u -> %d/%d (rehashed 0x32C).\n", oldD, oldT, newDisc, newTotal);
    return 0;
}

int PatchGodIdsAndType(const char *hdrPath, GodLogCallback logFn) {
    if (!hdrPath) return 1;
    std::vector<uint8_t> liveV;
    if (!ReadGodHeaderFile(hdrPath, liveV, logFn)) return 1;
    GameMeta em;
    bool isXbe = false;
    std::string exName;
    if (!ReadGodExecMetaQuick(hdrPath, em, isXbe, exName) || em.titleId == 0) {
        if (logFn) logFn("  [IDS ERR] Could not read valid TitleID from executable in '%s'\n", hdrPath);
        return 1;
    }
    uint8_t *live = &liveV.front();
    uint32_t newType = isXbe ? 0x00005000U : 0x00007000U;
    uint32_t mId32 = *(uint32_t *)em.mediaId;
    uint32_t newMid = isXbe ? 0U : (mId32 ? mId32 : em.titleId);
    WriteBE32(live + 0x344, newType);
    WriteBE32(live + 0x354, newMid);
    WriteBE32(live + 0x360, em.titleId);
    if (!RehashAndWriteGodHeaderFile(hdrPath, liveV, logFn)) return 1;
    if (logFn) logFn("  Synced IDs from %s: TID=%08X MID=%08X Type=%08X.\n", exName.c_str(), (unsigned int)em.titleId, (unsigned int)newMid, (unsigned int)newType);
    return 0;
}

int RepairGodSha1AndSvodHeader(const char *hdrPath, GodLogCallback logFn) {
    if (!hdrPath) return 1;
    std::vector<uint8_t> liveV;
    if (!ReadGodHeaderFile(hdrPath, liveV, logFn)) return 1;
    uint8_t *live = &liveV.front();
    std::string dataDir = std::string(hdrPath) + ".data";
    uint32_t parts = 0;
    uint64_t totalContainerBytes = 0;
    for (uint32_t p = 0; p < 64; ++p) {
        char pb[512] = {0};
        _snprintf(pb, sizeof(pb) - 1, "%s\\Data%04u", dataDir.c_str(), p);
        HANDLE hp = CreateFileA(pb, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hp == INVALID_HANDLE_VALUE) break;
        LARGE_INTEGER fsz;
        if (GetFileSizeEx(hp, &fsz) && fsz.QuadPart > 0) totalContainerBytes += (uint64_t)fsz.QuadPart;
        if (p == 0) {
            uint8_t mht[4096];
            DWORD mrd = 0;
            if (ReadFile(hp, mht, 4096, &mrd, NULL) && mrd == 4096) {
                uint8_t topHash[20];
                ComputeSha1(mht, 4096, topHash);
                memcpy(live + 0x37D, topHash, 20);
            }
        }
        CloseHandle(hp);
        parts++;
    }
    if (parts > 0) {
        WriteBE32(live + 0x39D, parts);
        WriteBE64(live + 0x3A1, totalContainerBytes);
    }
    if (!RehashAndWriteGodHeaderFile(hdrPath, liveV, logFn)) return 1;
    if (logFn) logFn("  Repaired SVOD topHash/parts (%u parts, %llu bytes) & header SHA-1 (0x32C).\n", (unsigned int)parts, (unsigned long long)totalContainerBytes);
    return 0;
}

int UnlockGodLicenseHeader(const char *hdrPath, GodLogCallback logFn) {
    if (!hdrPath) return 1;
    std::vector<uint8_t> liveV;
    if (!ReadGodHeaderFile(hdrPath, liveV, logFn)) return 1;
    uint8_t *live = &liveV.front();
    memcpy(live, "LIVE", 4);
    memset(live + 0x22C, 0xFF, 8);
    live[0x237] = 0x01;
    live[0x23B] = 0x01;
    memset(live + 0x23C, 0xFF, 8);
    live[0x247] = 0x01;
    if (!RehashAndWriteGodHeaderFile(hdrPath, liveV, logFn)) return 1;
    if (logFn) logFn("  Applied LIVE RGH/JTAG license unlock & rehashed SHA-1 (0x32C).\n");
    return 0;
}

int BackupGodHeaderToAppDir(const char *hdrPath, char *outBakPath, unsigned int cap, GodLogCallback logFn) {
    if (!hdrPath) {
        if (logFn) logFn("  [BACKUP ERR] hdrPath is NULL\n");
        return 1;
    }
    if (logFn) logFn("  [BACKUP] Source header: %s\n", hdrPath);
    std::vector<uint8_t> liveV;
    if (!ReadGodHeaderFile(hdrPath, liveV, logFn)) return 1;
    DWORD hdrSz = (DWORD)liveV.size();
    uint32_t tid = RdBE32(&liveV[0x360]);
    ForceCreateDirectoryTree("game:\\header_backups");
    std::string bakP = BuildHeaderBackupPath(hdrPath, tid);
    if (logFn) logFn("  [BACKUP] TID=%08X size=0x%lX -> target '%s'\n", (unsigned int)tid, (unsigned long)hdrSz, bakP.c_str());
    HANDLE hOut = CreateFileA(bakP.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hOut == INVALID_HANDLE_VALUE) {
        if (logFn) logFn("  [BACKUP ERR] CreateFileA(CREATE_ALWAYS) failed on '%s' (err=%lu)\n", bakP.c_str(), (unsigned long)GetLastError());
        return 1;
    }
    const char sig[8] = { 'O','M','N','I','B','A','K','1' };
    DWORD hw1 = 0, hw2 = 0;
    BOOL ok1 = WriteFile(hOut, sig, 8, &hw1, NULL);
    DWORD err1 = ok1 ? 0 : GetLastError();
    BOOL ok2 = ok1 ? WriteFile(hOut, &liveV.front(), hdrSz, &hw2, NULL) : FALSE;
    DWORD err2 = ok2 ? 0 : GetLastError();
    CloseHandle(hOut);
    if (!ok1 || hw1 != 8 || !ok2 || hw2 != hdrSz) {
        if (logFn) logFn("  [BACKUP ERR] WriteFile failed on '%s': sigOk=%d(%lu,err=%lu) dataOk=%d(%lu/%lu,err=%lu)\n",
                         bakP.c_str(), (int)ok1, (unsigned long)hw1, (unsigned long)err1, (int)ok2, (unsigned long)hw2, (unsigned long)hdrSz, (unsigned long)err2);
        return 1;
    }
    if (outBakPath && cap > 0) {
        _snprintf(outBakPath, cap - 1, "%s", bakP.c_str());
        outBakPath[cap - 1] = '\0';
    }
    if (logFn) logFn("  Header backed up (OMNIBAK1, 0x%lX bytes) to %s\n", (unsigned long)hdrSz, bakP.c_str());
    return 0;
}

int RestoreGodHeaderFromAppDir(const char *hdrPath, GodLogCallback logFn) {
    if (!hdrPath) {
        if (logFn) logFn("  [RESTORE ERR] hdrPath is NULL\n");
        return 1;
    }
    if (logFn) logFn("  [RESTORE] Target header: %s\n", hdrPath);
    std::vector<uint8_t> curV;
    if (!ReadGodHeaderFile(hdrPath, curV, logFn)) return 1;
    uint32_t tid = RdBE32(&curV[0x360]);
    std::string bakP = BuildHeaderBackupPath(hdrPath, tid);
    HANDLE hIn = CreateFileA(bakP.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hIn == INVALID_HANDLE_VALUE) {
        if (logFn) logFn("  [RESTORE ERR] No backup found at '%s' (err=%lu)\n", bakP.c_str(), (unsigned long)GetLastError());
        return 1;
    }
    LARGE_INTEGER bsz;
    if (!GetFileSizeEx(hIn, &bsz) || (bsz.QuadPart != 0xB008 && bsz.QuadPart != 0xB000 && bsz.QuadPart != 0xA008 && bsz.QuadPart != 0xA000)) {
        if (logFn) logFn("  [RESTORE ERR] Invalid backup file size on '%s': %llu bytes\n", bakP.c_str(), (unsigned long long)bsz.QuadPart);
        CloseHandle(hIn);
        return 1;
    }
    bool hasSig = (bsz.QuadPart == 0xB008 || bsz.QuadPart == 0xA008);
    DWORD hdrSz = (DWORD)(hasSig ? (bsz.QuadPart - 8) : bsz.QuadPart);
    std::vector<uint8_t> bakV(hdrSz, 0);
    DWORD rd = 0;
    if (hasSig) {
        char sig[8] = {0};
        if (!ReadFile(hIn, sig, 8, &rd, NULL) || rd != 8 || memcmp(sig, "OMNIBAK1", 8) != 0) {
            if (logFn) logFn("  [RESTORE ERR] Invalid OMNIBAK1 signature in '%s'\n", bakP.c_str());
            CloseHandle(hIn);
            return 1;
        }
    }
    BOOL okR = ReadFile(hIn, &bakV.front(), hdrSz, &rd, NULL);
    DWORD rdErr = okR ? 0 : GetLastError();
    CloseHandle(hIn);
    if (!okR || rd != hdrSz) {
        if (logFn) logFn("  [RESTORE ERR] ReadFile failed on '%s': read=%lu/%lu (err=%lu)\n", bakP.c_str(), (unsigned long)rd, (unsigned long)hdrSz, (unsigned long)rdErr);
        return 1;
    }
    if (memcmp(&bakV.front(), "LIVE", 4) != 0 && memcmp(&bakV.front(), "CON ", 4) != 0 && memcmp(&bakV.front(), "PIRS", 4) != 0) {
        if (logFn) logFn("  [RESTORE ERR] Backup '%s' has invalid STFS magic: %02X %02X %02X %02X\n", bakP.c_str(), bakV[0], bakV[1], bakV[2], bakV[3]);
        return 1;
    }
    HANDLE hOut = CreateFileA(hdrPath, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hOut == INVALID_HANDLE_VALUE) {
        if (logFn) logFn("  [RESTORE ERR] CreateFileA(WRITE) failed on '%s' (err=%lu)\n", hdrPath, (unsigned long)GetLastError());
        return 1;
    }
    DWORD hw = 0;
    BOOL ok = WriteFile(hOut, &bakV.front(), hdrSz, &hw, NULL);
    DWORD wrErr = ok ? 0 : GetLastError();
    CloseHandle(hOut);
    if (!ok || hw != hdrSz) {
        if (logFn) logFn("  [RESTORE ERR] WriteFile failed on '%s': wrote=%lu/%lu (err=%lu)\n", hdrPath, (unsigned long)hw, (unsigned long)hdrSz, (unsigned long)wrErr);
        return 1;
    }
    if (logFn) logFn("  Restored 0x%lX-byte header from %s\n", (unsigned long)hdrSz, bakP.c_str());
    return 0;
}

int HasGodHeaderBackup(const char *hdrPath) {
    if (!hdrPath) return 0;
    std::vector<uint8_t> curV;
    if (!ReadGodHeaderFile(hdrPath, curV)) return 0;
    uint32_t tid = RdBE32(&curV[0x360]);
    std::string bakP = BuildHeaderBackupPath(hdrPath, tid);
    return (GetFileAttributesA(bakP.c_str()) != INVALID_FILE_ATTRIBUTES) ? 1 : 0;
}

int DeleteGodHeaderBackup(const char *hdrPath, GodLogCallback logFn) {
    if (!hdrPath) return 1;
    std::vector<uint8_t> curV;
    if (!ReadGodHeaderFile(hdrPath, curV)) return 1;
    uint32_t tid = RdBE32(&curV[0x360]);
    std::string bakP = BuildHeaderBackupPath(hdrPath, tid);
    if (GetFileAttributesA(bakP.c_str()) == INVALID_FILE_ATTRIBUTES) {
        if (logFn) logFn("  No backup found at %s\n", bakP.c_str());
        return 1;
    }
    if (!DeleteFileA(bakP.c_str())) {
        if (logFn) logFn("  Failed to delete %s\n", bakP.c_str());
        return 1;
    }
    if (logFn) logFn("  Deleted header backup: %s\n", bakP.c_str());
    return 0;
}

static DiscStream *OpenGodDiscStreamHelper(const char *hdrPath) {
    GodDiscStream *gs = new GodDiscStream();
    if (!gs->Open(hdrPath)) { delete gs; return NULL; }
    return gs;
}

int VerifyGodFullIntegrity(const char *hdrPath, GodLogCallback logFn) {
    if (!hdrPath) return 1;
    std::vector<uint8_t> hdrV;
    if (!ReadGodHeaderFile(hdrPath, hdrV)) {
        if (logFn) logFn("\x8D" "Error:\x9D" " Cannot read GOD header: %s\n", hdrPath);
        return 1;
    }
    uint8_t calcHdrSha[20] = {0};
    ComputeSha1(&hdrV[0x344], 0xACBC, calcHdrSha);
    bool hdrShaOk = (memcmp(calcHdrSha, &hdrV[0x32C], 20) == 0);
    if (logFn) logFn("  Header SHA-1: %s\n", hdrShaOk ? "\x8E" "OK\x9D" : "\x8D" "MISMATCH\x9D");

    uint32_t expectedParts = RdBE32(&hdrV[0x39D]);
    std::string dataDir = std::string(hdrPath) + ".data";
    uint32_t foundParts = 0;
    for (uint32_t pi = 0; pi < 256; ++pi) {
        char pn[512]; _snprintf(pn, sizeof(pn), "%s\\Data%04u", dataDir.c_str(), pi);
        if (GetFileAttributesA(pn) == INVALID_FILE_ATTRIBUTES) break;
        foundParts++;
    }
    if (logFn) logFn("  Data Parts: %u found (header expects %u)\n", foundParts, expectedParts);
    if (foundParts == 0) {
        if (logFn) logFn("\x8D" "FAIL:\x9D" " No Data0000.. files found in %s\n", dataDir.c_str());
        return 1;
    }

    int errors = hdrShaOk ? 0 : 1;
    if (expectedParts > 0 && foundParts != expectedParts) errors++;

    std::vector<uint8_t> mht(BLOCK_SIZE, 0), sht(BLOCK_SIZE, 0);
    for (uint32_t pi = 0; pi < foundParts; ++pi) {
        char pn[512]; _snprintf(pn, sizeof(pn), "%s\\Data%04u", dataDir.c_str(), pi);
        HANDLE hf = CreateFileA(pn, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hf == INVALID_HANDLE_VALUE) { errors++; continue; }
        LARGE_INTEGER fsz; GetFileSizeEx(hf, &fsz);
        DWORD rd = 0;
        if (fsz.QuadPart < (LONGLONG)BLOCK_SIZE || !ReadFile(hf, &mht.front(), BLOCK_SIZE, &rd, NULL) || rd != BLOCK_SIZE) {
            CloseHandle(hf);
            if (logFn) logFn("  \x8D" "FAIL:\x9D" " Data%04u unreadable/truncated\n", pi);
            errors++;
            continue;
        }
        if (pi == 0) {
            uint8_t calcTop[20] = {0};
            ComputeSha1(&mht.front(), BLOCK_SIZE, calcTop);
            bool topOk = (memcmp(calcTop, &hdrV[0x37D], 20) == 0);
            if (logFn) logFn("  Data0000 Root Hash: %s\n", topOk ? "\x8E" "OK\x9D" : "\x8D" "MISMATCH\x9D");
            if (!topOk) errors++;
        }
        uint64_t totalBlks = (uint64_t)fsz.QuadPart / BLOCK_SIZE;
        uint32_t subTablesChecked = 0, subTableFails = 0;
        // Layout inside each Data00xx part: MHT at block 0, then groups of (1 SHT + up to 204 data blocks)
        uint64_t blk = 1;
        uint32_t mhtIdx = 0;
        while (blk < totalBlks && mhtIdx < 204) {
            LARGE_INTEGER seekPos; seekPos.QuadPart = (LONGLONG)(blk * BLOCK_SIZE);
            if (!SetFilePointerEx(hf, seekPos, NULL, FILE_BEGIN) || !ReadFile(hf, &sht.front(), BLOCK_SIZE, &rd, NULL) || rd != BLOCK_SIZE) {
                subTableFails++;
                break;
            }
            uint8_t calcSht[20] = {0};
            ComputeSha1(&sht.front(), BLOCK_SIZE, calcSht);
            if (memcmp(calcSht, &mht[mhtIdx * 20], 20) != 0) subTableFails++;
            subTablesChecked++;
            mhtIdx++;
            blk += 205ULL; // 1 SHT + 204 data blocks
        }
        CloseHandle(hf);
        if (subTableFails > 0) {
            errors += (int)subTableFails;
            if (logFn) logFn("  Data%04u: \x8D" "%u/%u hash tables FAILED\x9D" "\n", pi, subTableFails, subTablesChecked);
        } else if (logFn && (pi == 0 || pi + 1 == foundParts || (pi % 8 == 0))) {
            logFn("  Verified Data%04u (%u hash tables OK)...\n", pi, subTablesChecked);
        }
    }

    if (logFn) {
        if (errors == 0) logFn("\x8E" "INTEGRITY CHECK PASSED: All %u parts & hash tables verified!\x9D" "\n", foundParts);
        else logFn("\x8D" "INTEGRITY CHECK FOUND %d ISSUE(S)!\x9D" "\n", errors);
    }
    return errors == 0 ? 0 : 1;
}

class SingleExecFileStream : public DiscStream {
    HANDLE hf;
    uint64_t fsz;
public:
    SingleExecFileStream() : hf(INVALID_HANDLE_VALUE), fsz(0) {}
    ~SingleExecFileStream() { if (hf != INVALID_HANDLE_VALUE) CloseHandle(hf); }
    bool Open(const char *path) {
        hf = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hf == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER li;
        if (!GetFileSizeEx(hf, &li) || li.QuadPart <= 0) { CloseHandle(hf); hf = INVALID_HANDLE_VALUE; return false; }
        fsz = (uint64_t)li.QuadPart;
        return true;
    }
    uint64_t TotalBytes() const { return fsz; }
    bool ReadBytes(uint64_t offset, void *buf, size_t len) {
        if (hf == INVALID_HANDLE_VALUE || offset >= fsz) return false;
        LARGE_INTEGER li; li.QuadPart = (LONGLONG)offset;
        if (!SetFilePointerEx(hf, li, NULL, FILE_BEGIN)) return false;
        DWORD rd = 0;
        return ReadFile(hf, buf, (DWORD)len, &rd, NULL) && rd == (DWORD)len;
    }
};

bool ExtractFolderGameTitle(const char *folderPath, char *outTitle, unsigned int outCap, int *outIsXbe) {
    if (!folderPath || !outTitle || outCap < 2) return false;
    outTitle[0] = '\0';
    if (outIsXbe) *outIsXbe = 0;

    std::string base(folderPath);
    while (!base.empty() && base[base.size() - 1] == '\\') base.resize(base.size() - 1);
    std::string xexPath = base + "\\default.xex";
    std::string xbePath = base + "\\default.xbe";
    bool isXbe = false;
    std::string execPath;
    if (GetFileAttributesA(xexPath.c_str()) != INVALID_FILE_ATTRIBUTES) { execPath = xexPath; isXbe = false; }
    else if (GetFileAttributesA(xbePath.c_str()) != INVALID_FILE_ATTRIBUTES) { execPath = xbePath; isXbe = true; }
    else return false;

    if (outIsXbe) *outIsXbe = isXbe ? 1 : 0;
    SingleExecFileStream fs;
    if (!fs.Open(execPath.c_str())) return false;

    GameMeta meta; meta.Reset();
    uint32_t execSz = (fs.TotalBytes() > 0x7FFFFFFFULL) ? 0x7FFFFFFFU : (uint32_t)fs.TotalBytes();
    if (isXbe) ParseXbeMetadata(&fs, 0, execSz, meta);
    else ParseXexMetadata(&fs, 0, execSz, meta);

    unsigned int o = 0;
    for (int i = 0; i < 127 && meta.titleName[i] && o + 1 < outCap; ++i) {
        wchar_t wc = meta.titleName[i];
        outTitle[o++] = (wc >= 32 && wc < 127) ? (char)wc : ' ';
    }
    outTitle[o] = '\0';
    while (o > 0 && outTitle[o - 1] == ' ') outTitle[--o] = '\0';
    if (!outTitle[0]) {
        const char *nm = strrchr(base.c_str(), '\\');
        strncpy(outTitle, nm ? (nm + 1) : base.c_str(), outCap - 1);
        outTitle[outCap - 1] = '\0';
    }
    return true;
}

int DetectSourceCategory(const char *sourcePath) {
    if (!sourcePath || !*sourcePath) return 0;
    if (_strnicmp(sourcePath, "Cdrom0:", 7) == 0) return 0;
    DWORD attr = GetFileAttributesA(sourcePath);
    if (attr == INVALID_FILE_ATTRIBUTES) return 0;
    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        std::string base(sourcePath);
        while (!base.empty() && base[base.size() - 1] == '\\') base.resize(base.size() - 1);
        if (GetFileAttributesA((base + "\\default.xbe").c_str()) != INVALID_FILE_ATTRIBUTES) return 1;
        return 0;
    }
    size_t slen = strlen(sourcePath);
    bool looksIso = (slen > 4 && _stricmp(sourcePath + slen - 4, ".iso") == 0) ||
                    (slen > 5 && _stricmp(sourcePath + slen - 5, ".xiso") == 0) ||
                    (slen > 8 && _stricmp(sourcePath + slen - 8, ".iso.001") == 0) ||
                    (slen > 8 && _stricmp(sourcePath + slen - 8, ".iso.000") == 0) ||
                    (slen > 7 && _stricmp(sourcePath + slen - 7, ".iso.00") == 0);
    if (looksIso) {
        SplitIsoStream iso;
        if (iso.Open(sourcePath)) {
            uint8_t s32[2048];
            if (iso.ReadBytes(32 * SECTOR_SIZE, s32, 2048) && memcmp(s32, "MICROSOFT*XBOX*MEDIA", 20) == 0) {
                uint32_t rootSec = Swap32(*(uint32_t *)(s32 + 20)), rootSz = Swap32(*(uint32_t *)(s32 + 24));
                std::vector<XisoDirEntry> ents;
                ListXisoDirectory(&iso, rootSec, rootSz, ents);
                for (size_t i = 0; i < ents.size(); ++i) {
                    if (!ents[i].isDir && _stricmp(ents[i].name.c_str(), "default.xbe") == 0) return 1;
                }
            }
        }
        return 0;
    }
    FILE *f = fopen(sourcePath, "rb");
    if (f) {
        uint8_t hdr[0x370];
        size_t rd = fread(hdr, 1, sizeof(hdr), f);
        fclose(f);
        if (rd >= 0x368 && (memcmp(hdr, "CON ", 4) == 0 || memcmp(hdr, "LIVE", 4) == 0 || memcmp(hdr, "PIRS", 4) == 0)) {
            uint32_t ctype = RdBE32(hdr + 0x344);
            uint32_t tid   = RdBE32(hdr + 0x360);
            if (ctype == 0x00005000U) return 1;
            if (ctype == 0x00007000U) return 0;
            if (ctype == 0x00000002U || ctype == 0x000D0000U || ctype == 0x000B0000U) return 2;
            if (ctype == 0x00000001U) {
                char tidHex[16]; _snprintf(tidHex, sizeof(tidHex), "%08X", tid);
                const char *drives[] = { "Hdd1:\\", "Usb0:\\", "Usb1:\\" };
                for (int d = 0; d < 3; ++d) {
                    if (GetFileAttributesA((std::string(drives[d]) + "Content\\0000000000000000\\" + tidHex + "\\00005000").c_str()) != INVALID_FILE_ATTRIBUTES) return 4;
                    if (GetFileAttributesA((std::string(drives[d]) + "Content\\0000000000000000\\" + tidHex + "\\00007000").c_str()) != INVALID_FILE_ATTRIBUTES) return 3;
                }
                uint32_t lo = tid & 0xFFFFU;
                return (tid != 0 && (tid >> 16) != 0xFFFEU && lo > 0 && lo < 0x07D0U) ? 4 : 3;
            }
        }
    }
    return 0;
}

// ============================================================================
// Direct Single-Pass Streaming ZIP (.zip / .zip.001) -> GOD & Folder
// ============================================================================
struct OmniSplitZipSeg {
    std::string path;
    uint64_t startOff;
    uint64_t size;
};

class OmniSplitZipReader {
    std::vector<OmniSplitZipSeg> segs;
    uint64_t totalSz;
    int cachedIdx;
    HANDLE cachedH;
public:
    OmniSplitZipReader() : totalSz(0), cachedIdx(-1), cachedH(INVALID_HANDLE_VALUE) {}
    ~OmniSplitZipReader() { Close(); }
    void Close() {
        if (cachedH != INVALID_HANDLE_VALUE) { CloseHandle(cachedH); cachedH = INVALID_HANDLE_VALUE; }
        cachedIdx = -1;
        segs.clear();
        totalSz = 0;
    }
    bool Open(const char *path) {
        Close();
        if (!path || !*path) return false;
        std::string p(path);
        size_t len = p.size();
        bool isSplit = (len > 4 && p[len - 4] == '.' && isdigit((unsigned char)p[len - 3]) &&
                        isdigit((unsigned char)p[len - 2]) && isdigit((unsigned char)p[len - 1]));
        if (isSplit) {
            std::string prefix = p.substr(0, len - 3);
            uint64_t cur = 0;
            for (int i = 1; i <= 999; ++i) {
                char partPath[512];
                _snprintf(partPath, sizeof(partPath), "%s%03d", prefix.c_str(), i);
                HANDLE h = CreateFileA(partPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                if (h == INVALID_HANDLE_VALUE) break;
                LARGE_INTEGER sz;
                BOOL ok = GetFileSizeEx(h, &sz);
                CloseHandle(h);
                if (!ok || sz.QuadPart <= 0) break;
                OmniSplitZipSeg s;
                s.path = partPath;
                s.startOff = cur;
                s.size = (uint64_t)sz.QuadPart;
                segs.push_back(s);
                cur += s.size;
            }
            totalSz = cur;
            return !segs.empty();
        } else {
            HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h == INVALID_HANDLE_VALUE) return false;
            LARGE_INTEGER sz;
            BOOL ok = GetFileSizeEx(h, &sz);
            CloseHandle(h);
            if (!ok || sz.QuadPart <= 0) return false;
            OmniSplitZipSeg s;
            s.path = path;
            s.startOff = 0;
            s.size = (uint64_t)sz.QuadPart;
            segs.push_back(s);
            totalSz = s.size;
            return true;
        }
    }
    uint64_t Size() const { return totalSz; }
    size_t ReadAt(uint64_t offset, void *buf, size_t n) {
        if (!buf || n == 0 || offset >= totalSz) return 0;
        uint8_t *dst = (uint8_t *)buf;
        size_t done = 0;
        if (offset + n > totalSz) n = (size_t)(totalSz - offset);
        while (done < n) {
            uint64_t pos = offset + done;
            int segIdx = -1;
            for (size_t i = 0; i < segs.size(); ++i) {
                if (pos >= segs[i].startOff && pos < segs[i].startOff + segs[i].size) { segIdx = (int)i; break; }
            }
            if (segIdx < 0) break;
            if (cachedIdx != segIdx) {
                if (cachedH != INVALID_HANDLE_VALUE) { CloseHandle(cachedH); cachedH = INVALID_HANDLE_VALUE; }
                cachedH = CreateFileA(segs[segIdx].path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
                if (cachedH == INVALID_HANDLE_VALUE) break;
                cachedIdx = segIdx;
            }
            uint64_t rel = pos - segs[segIdx].startOff;
            uint64_t avail = segs[segIdx].size - rel;
            size_t want = n - done;
            if ((uint64_t)want > avail) want = (size_t)avail;
            LARGE_INTEGER li; li.QuadPart = (LONGLONG)rel;
            if (!SetFilePointerEx(cachedH, li, NULL, FILE_BEGIN)) break;
            DWORD rb = 0;
            if (!ReadFile(cachedH, dst + done, (DWORD)want, &rb, NULL) || rb == 0) break;
            done += rb;
        }
        return done;
    }
};

static size_t OmniZipSplitReadCb(void *opaque, mz_uint64 fileOfs, void *buf, size_t n) {
    OmniSplitZipReader *r = (OmniSplitZipReader *)opaque;
    if (!r) return 0;
    return r->ReadAt((uint64_t)fileOfs, buf, n);
}

struct OmniZipToGodState {
    std::string stageDataDir;
    std::string dispName;
    GodLogCallback logFn;

    uint64_t isoCursor;
    uint64_t isoTotalSize;
    bool partitionFound;
    uint64_t partitionOffset;
    uint64_t partBytesFed;
    bool ioError;

    uint64_t candOffsets[4];
    bool candChecked[4];
    uint8_t candMagic[4][20];
    uint8_t *sec0to31;

    uint8_t *blockBuf;
    uint8_t *masterTbl;
    uint8_t *subTbls;
    size_t blockBufUsed;

    HANDLE hPart;
    uint32_t curPart;
    uint32_t curSubIdx;
    uint64_t blocksInCurPart;
    uint64_t totalStreamedBlocks;
    std::vector<uint8_t> allMhts;
    DWORD lastTick;

    OmniZipToGodState()
        : logFn(NULL), isoCursor(0), isoTotalSize(0), partitionFound(false), partitionOffset(0),
          partBytesFed(0), ioError(false), sec0to31(NULL), blockBuf(NULL), masterTbl(NULL),
          subTbls(NULL), blockBufUsed(0), hPart(INVALID_HANDLE_VALUE), curPart(0), curSubIdx(0),
          blocksInCurPart(0), totalStreamedBlocks(0), lastTick(0) {
        candOffsets[0] = 0ULL;
        candOffsets[1] = 0x02080000ULL;
        candOffsets[2] = 0x0FD90000ULL;
        candOffsets[3] = 0x18300000ULL;
        memset(candChecked, 0, sizeof(candChecked));
        memset(candMagic, 0, sizeof(candMagic));
    }

    bool Init() {
        sec0to31 = (uint8_t *)calloc(1, 65536);
        blockBuf = (uint8_t *)malloc((size_t)(BLOCKS_PER_SUBTABLE * BLOCK_SIZE));
        masterTbl = (uint8_t *)malloc((size_t)BLOCK_SIZE);
        subTbls = (uint8_t *)malloc((size_t)(SUBTABLES_PER_PART * BLOCK_SIZE));
        lastTick = GetTickCount();
        return (sec0to31 && blockBuf && masterTbl && subTbls);
    }

    void Cleanup() {
        if (hPart != INVALID_HANDLE_VALUE) { CloseHandle(hPart); hPart = INVALID_HANDLE_VALUE; }
        if (sec0to31) { free(sec0to31); sec0to31 = NULL; }
        if (blockBuf) { free(blockBuf); blockBuf = NULL; }
        if (masterTbl) { free(masterTbl); masterTbl = NULL; }
        if (subTbls) { free(subTbls); subTbls = NULL; }
    }

    bool OpenNextPart() {
        char partPath[512];
        _snprintf(partPath, sizeof(partPath), "%s\\Data%04u", stageDataDir.c_str(), curPart);
        hPart = CreateFileA(partPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hPart == INVALID_HANDLE_VALUE) { ioError = true; return false; }
        memset(masterTbl, 0, (size_t)BLOCK_SIZE);
        memset(subTbls, 0, (size_t)(SUBTABLES_PER_PART * BLOCK_SIZE));
        DWORD wHdr = 0;
        if (!WriteFile(hPart, masterTbl, (DWORD)BLOCK_SIZE, &wHdr, NULL) || wHdr != (DWORD)BLOCK_SIZE) {
            ioError = true; return false;
        }
        curSubIdx = 0;
        blocksInCurPart = 0;
        return true;
    }

    bool FinalizeCurrentPart() {
        if (hPart == INVALID_HANDLE_VALUE) return true;
        memset(masterTbl, 0, (size_t)BLOCK_SIZE);
        for (uint32_t s = 0; s < curSubIdx; ++s)
            ComputeSha1(subTbls + ((size_t)s * (size_t)BLOCK_SIZE), (size_t)BLOCK_SIZE, masterTbl + ((size_t)s * 20));
        size_t oldSz = allMhts.size();
        allMhts.resize(oldSz + (size_t)BLOCK_SIZE);
        memcpy(&allMhts[oldSz], masterTbl, (size_t)BLOCK_SIZE);

        LARGE_INTEGER li; li.QuadPart = 0;
        SetFilePointerEx(hPart, li, NULL, FILE_BEGIN);
        DWORD w1 = 0;
        if (!WriteFile(hPart, masterTbl, (DWORD)BLOCK_SIZE, &w1, NULL) || w1 != (DWORD)BLOCK_SIZE) {
            ioError = true; CloseHandle(hPart); hPart = INVALID_HANDLE_VALUE; return false;
        }
        CloseHandle(hPart);
        hPart = INVALID_HANDLE_VALUE;
        curPart++;
        curSubIdx = 0;
        blocksInCurPart = 0;
        return true;
    }

    bool FlushSubtable(bool isFinal) {
        if (blockBufUsed > 0) {
            uint32_t chunkBlocks = (uint32_t)((blockBufUsed + BLOCK_SIZE - 1) / BLOCK_SIZE);
            size_t chunkBytes = (size_t)chunkBlocks * (size_t)BLOCK_SIZE;
            if (chunkBytes > blockBufUsed) memset(blockBuf + blockBufUsed, 0, chunkBytes - blockBufUsed);
            if (hPart == INVALID_HANDLE_VALUE && !OpenNextPart()) return false;

            uint8_t *subBase = subTbls + ((size_t)curSubIdx * (size_t)BLOCK_SIZE);
            memset(subBase, 0, (size_t)BLOCK_SIZE);
            for (uint32_t eb = 0; eb < chunkBlocks; ++eb)
                ComputeSha1(blockBuf + ((size_t)eb * (size_t)BLOCK_SIZE), (size_t)BLOCK_SIZE, subBase + ((size_t)eb * 20));
            DWORD wSub = 0, wDat = 0;
            if (!WriteFile(hPart, subBase, (DWORD)BLOCK_SIZE, &wSub, NULL) || wSub != (DWORD)BLOCK_SIZE ||
                !WriteFile(hPart, blockBuf, (DWORD)chunkBytes, &wDat, NULL) || wDat != (DWORD)chunkBytes) {
                ioError = true; return false;
            }
            curSubIdx++;
            blocksInCurPart += chunkBlocks;
            totalStreamedBlocks += chunkBlocks;
            blockBufUsed = 0;

            DWORD now = GetTickCount();
            if (logFn && (now - lastTick >= 750 || isFinal)) {
                lastTick = now;
                uint64_t expectedPart = (isoTotalSize > partitionOffset) ? (isoTotalSize - partitionOffset) : partBytesFed;
                unsigned int pct = expectedPart > 0 ? (unsigned int)((partBytesFed * 100ULL) / expectedPart) : 100;
                if (pct > 100) pct = 100;
                logFn("ZIP->GOD [%s]: %u%% (%.1f / %.1f MB) [Part %u]\n",
                      dispName.c_str(), pct, partBytesFed / (1024.0 * 1024.0), expectedPart / (1024.0 * 1024.0), curPart + 1);
            }
            if (curSubIdx >= SUBTABLES_PER_PART) {
                if (!FinalizeCurrentPart()) return false;
            }
        }
        if (isFinal && hPart != INVALID_HANDLE_VALUE) {
            if (!FinalizeCurrentPart()) return false;
        }
        return true;
    }

    bool FeedPartitionBytes(const uint8_t *data, size_t len) {
        const size_t maxBuf = (size_t)(BLOCKS_PER_SUBTABLE * BLOCK_SIZE);
        size_t off = 0;
        while (off < len) {
            size_t take = len - off;
            if (take > maxBuf - blockBufUsed) take = maxBuf - blockBufUsed;
            memcpy(blockBuf + blockBufUsed, data + off, take);
            blockBufUsed += take;
            off += take;
            partBytesFed += take;
            if (blockBufUsed == maxBuf) {
                if (!FlushSubtable(false)) return false;
            }
        }
        return true;
    }
};

static size_t OmniZipToGodWriteCb(void *opaque, mz_uint64 fileOfs, const void *buf, size_t n) {
    OmniZipToGodState *st = (OmniZipToGodState *)opaque;
    if (!st || st->ioError) return 0;
    const uint8_t *src = (const uint8_t *)buf;
    uint64_t chunkStart = (uint64_t)fileOfs;
    uint64_t chunkEnd = chunkStart + (uint64_t)n;

    if (!st->partitionFound) {
        for (int i = 0; i < 4; ++i) {
            if (st->candChecked[i]) continue;
            uint64_t cOff = st->candOffsets[i];
            uint64_t sEnd = cOff + 65536ULL;
            uint64_t mStart = sEnd;
            uint64_t mEnd = mStart + 20ULL;
            if (chunkStart < sEnd && chunkEnd > cOff) {
                uint64_t ovStart = (chunkStart > cOff) ? chunkStart : cOff;
                uint64_t ovEnd = (chunkEnd < sEnd) ? chunkEnd : sEnd;
                memcpy(st->sec0to31 + (size_t)(ovStart - cOff), src + (size_t)(ovStart - chunkStart), (size_t)(ovEnd - ovStart));
            }
            if (chunkStart < mEnd && chunkEnd > mStart) {
                uint64_t ovStart = (chunkStart > mStart) ? chunkStart : mStart;
                uint64_t ovEnd = (chunkEnd < mEnd) ? chunkEnd : mEnd;
                memcpy(st->candMagic[i] + (size_t)(ovStart - mStart), src + (size_t)(ovStart - chunkStart), (size_t)(ovEnd - ovStart));
            }
            if (chunkEnd >= mEnd) {
                st->candChecked[i] = true;
                if (memcmp(st->candMagic[i], "MICROSOFT*XBOX*MEDIA", 20) == 0) {
                    st->partitionFound = true;
                    st->partitionOffset = cOff;
                    if (st->logFn) st->logFn("  Direct ZIP->GOD: Detected XISO partition at 0x%I64X (skipping temp ISO!)\n", cOff);
                    if (!st->FeedPartitionBytes(st->sec0to31, 65536)) return 0;
                    if (chunkStart <= mStart) {
                        size_t sliceOff = (size_t)(mStart - chunkStart);
                        if (!st->FeedPartitionBytes(src + sliceOff, n - sliceOff)) return 0;
                    } else {
                        size_t prevMagicBytes = (size_t)(chunkStart - mStart);
                        if (prevMagicBytes > 0 && !st->FeedPartitionBytes(st->candMagic[i], prevMagicBytes)) return 0;
                        if (!st->FeedPartitionBytes(src, n)) return 0;
                    }
                    break;
                }
            }
        }
    } else {
        if (!st->FeedPartitionBytes(src, n)) return 0;
    }
    st->isoCursor = chunkEnd;
    return n;
}

int ConvertZipToGodDirect(const char *zipPath, const char *driveRoot, const char *fallbackTitle, GodLogCallback logFn) {
    if (!zipPath || !driveRoot) return 2;

    OmniSplitZipReader input;
    if (!input.Open(zipPath)) return 2;

    mz_zip_archive zip;
    memset(&zip, 0, sizeof(zip));
    zip.m_pRead = OmniZipSplitReadCb;
    zip.m_pIO_opaque = &input;
    if (!mz_zip_reader_init(&zip, (mz_uint64)input.Size(), 0)) { input.Close(); return 2; }

    mz_uint count = mz_zip_reader_get_num_files(&zip);
    int isoEntryIdx = -1, isoCount = 0;
    mz_zip_archive_file_stat isoStat;
    memset(&isoStat, 0, sizeof(isoStat));
    for (mz_uint i = 0; i < count; ++i) {
        if (mz_zip_reader_is_file_a_directory(&zip, i)) continue;
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
        size_t nlen = strlen(st.m_filename);
        if (nlen > 4 && _stricmp(st.m_filename + nlen - 4, ".iso") == 0) {
            isoCount++; isoEntryIdx = (int)i; isoStat = st;
        }
    }
    if (isoCount != 1 || isoEntryIdx < 0 || isoStat.m_uncomp_size < 64ULL * SECTOR_SIZE || isoStat.m_is_encrypted) {
        mz_zip_reader_end(&zip); input.Close(); return 2;
    }

    std::string drv = driveRoot;
    if (!drv.empty() && drv[drv.size() - 1] != '\\') drv += "\\";
    std::string cleanRoot = drv + "Content\\0000000000000000";
    std::string stageDataDir = cleanRoot + "\\_omni_zipgod.data";
    DeletePathRecursive(stageDataDir.c_str());
    ForceCreateDirectoryTree(stageDataDir.c_str());

    OmniZipToGodState streamState;
    streamState.stageDataDir = stageDataDir;
    streamState.dispName = (fallbackTitle && *fallbackTitle) ? fallbackTitle : isoStat.m_filename;
    streamState.logFn = logFn;
    streamState.isoTotalSize = (uint64_t)isoStat.m_uncomp_size;
    if (!streamState.Init()) {
        mz_zip_reader_end(&zip); input.Close(); DeletePathRecursive(stageDataDir.c_str()); return 1;
    }

    if (logFn) logFn("Direct ZIP->GOD streaming: %s (%.1f MB ISO)\n", isoStat.m_filename, (double)isoStat.m_uncomp_size / (1024.0 * 1024.0));
    bool okExtract = mz_zip_reader_extract_to_callback(&zip, (mz_uint)isoEntryIdx, OmniZipToGodWriteCb, &streamState, 0) != 0;
    mz_zip_reader_end(&zip);
    input.Close();

    if (okExtract && streamState.partitionFound && !streamState.ioError)
        okExtract = streamState.FlushSubtable(true);

    bool foundPart = streamState.partitionFound;
    bool hadIoErr = streamState.ioError;
    uint32_t streamedParts = streamState.curPart;
    uint64_t streamedBlocks = streamState.totalStreamedBlocks;
    uint64_t rawPartBytes = streamState.partBytesFed;
    std::vector<uint8_t> allMhts = streamState.allMhts;
    streamState.Cleanup();

    if (!foundPart) { DeletePathRecursive(stageDataDir.c_str()); return 2; }
    if (!okExtract || hadIoErr || streamedParts == 0 || streamedBlocks == 0) { DeletePathRecursive(stageDataDir.c_str()); return 1; }

    if (logFn) logFn("  Reading XISO root directory & executable metadata from streamed GOD...\n");
    GodDiscStream *disc = new GodDiscStream();
    if (!disc->OpenDataDir(stageDataDir.c_str())) { delete disc; DeletePathRecursive(stageDataDir.c_str()); return 1; }

    uint8_t sec32[2048];
    if (!disc->ReadBytes(32 * SECTOR_SIZE, sec32, sizeof(sec32)) || memcmp(sec32, "MICROSOFT*XBOX*MEDIA", 20) != 0) {
        delete disc; DeletePathRecursive(stageDataDir.c_str()); return 2;
    }
    uint32_t rootSector = Swap32(*(uint32_t *)(sec32 + 20));
    uint32_t rootSize = Swap32(*(uint32_t *)(sec32 + 24));
    std::vector<XisoDirEntry> rootEntries;
    ListXisoDirectory(disc, rootSector, rootSize, rootEntries);

    bool isXbe = false;
    const XisoDirEntry *execEntry = NULL;
    const XisoDirEntry *contentEntry = NULL;
    for (size_t i = 0; i < rootEntries.size(); ++i) {
        if (!rootEntries[i].isDir && _stricmp(rootEntries[i].name.c_str(), "default.xex") == 0) { execEntry = &rootEntries[i]; isXbe = false; }
        else if (!rootEntries[i].isDir && _stricmp(rootEntries[i].name.c_str(), "default.xbe") == 0 && !execEntry) { execEntry = &rootEntries[i]; isXbe = true; }
        else if (rootEntries[i].isDir && _stricmp(rootEntries[i].name.c_str(), "Content") == 0) { contentEntry = &rootEntries[i]; }
    }

    if (contentEntry) {
        std::vector<XisoDirEntry> sub;
        ListXisoDirectory(disc, contentEntry->sector, contentEntry->size, sub);
        for (size_t i = 0; i < sub.size(); ++i) {
            if (sub[i].isDir && strcmp(sub[i].name.c_str(), "0000000000000000") == 0) {
                if (logFn) logFn("Detected DLC/Install Content folder! Extracting packages...\n");
                if (!ExtractXisoTree(disc, sub[i].sector, sub[i].size, cleanRoot, logFn)) {
                    delete disc; DeletePathRecursive(stageDataDir.c_str()); return 1;
                }
                std::vector<XisoDirEntry> pkgCheck;
                ListXisoDirectory(disc, sub[i].sector, sub[i].size, pkgCheck);
                if (!pkgCheck.empty() && SumNonContentBytes(disc, rootSector, rootSize, true) < 150ULL * 1024ULL * 1024ULL) {
                    if (logFn) logFn("Install/DLC disc complete (no standalone GOD required).\n");
                    delete disc; DeletePathRecursive(stageDataDir.c_str()); return 0;
                }
            }
        }
    }

    XisoDirEntry fallbackXbe;
    if (!execEntry) {
        std::vector<std::pair<uint32_t, uint32_t> > dirQueue;
        dirQueue.push_back(std::make_pair(rootSector, rootSize));
        uint32_t bestXbeSz = 0;
        for (size_t qIdx = 0; qIdx < dirQueue.size() && qIdx < 64; ++qIdx) {
            std::vector<XisoDirEntry> curList;
            ListXisoDirectory(disc, dirQueue[qIdx].first, dirQueue[qIdx].second, curList);
            for (size_t i = 0; i < curList.size(); ++i) {
                if (curList[i].isDir) dirQueue.push_back(std::make_pair(curList[i].sector, curList[i].size));
                else {
                    size_t nlen = curList[i].name.size();
                    if (nlen > 4 && _strnicmp(curList[i].name.c_str() + nlen - 4, ".xbe", 4) == 0) {
                        if (!execEntry || _stricmp(curList[i].name.c_str(), "default.xbe") == 0 || curList[i].size > bestXbeSz) {
                            fallbackXbe = curList[i]; execEntry = &fallbackXbe; isXbe = true; bestXbeSz = curList[i].size;
                        }
                    }
                }
            }
        }
    }

    std::vector<uint8_t> nxeIconChunk;
    for (size_t i = 0; i < rootEntries.size(); ++i) {
        if (!rootEntries[i].isDir && _stricmp(rootEntries[i].name.c_str(), "nxeart") == 0 && rootEntries[i].size >= 0x971A) {
            std::vector<uint8_t> nxeBuf(0x971A - 0x1712, 0);
            if (disc->ReadBytes((uint64_t)rootEntries[i].sector * SECTOR_SIZE + 0x1712, &nxeBuf.front(), nxeBuf.size())) {
                const uint8_t *np = &nxeBuf.front();
                uint32_t sz1 = RdBE32(np), sz2 = RdBE32(np + 4);
                if (sz1 > 8 && sz1 <= 16384 && sz2 <= 16384 && *(np + 8) == 0x89 && *(np + 9) == 0x50) {
                    nxeIconChunk = nxeBuf;
                }
            }
            break;
        }
    }

    GameMeta meta;
    meta.titleId = 0; memset(meta.mediaId, 0, sizeof(meta.mediaId));
    meta.discNum = 1; meta.totalDiscs = 1; meta.platform = 0; meta.execType = 0;
    memset(meta.titleName, 0, sizeof(meta.titleName));
    if (!execEntry || !(isXbe ? ParseXbeMetadata(disc, execEntry->sector, execEntry->size, meta) : ParseXexMetadata(disc, execEntry->sector, execEntry->size, meta))) {
        if (!execEntry) { delete disc; DeletePathRecursive(stageDataDir.c_str()); return 1; }
        meta.titleId = 0x584807D1; meta.discNum = 1; meta.totalDiscs = 1;
    }
    if (!IsValidPngBytes(meta.pngIcon, 65536)) {
        ExtractIconFromDiscAssets(disc, rootSector, rootSize, nxeIconChunk, meta.pngIcon);
    }
    if (const char *dbName = LookupTitleById(meta.titleId)) {
        for (int k = 0; k < 127 && dbName[k]; ++k) { meta.titleName[k] = (wchar_t)(unsigned char)dbName[k]; meta.titleName[k + 1] = 0; }
    }

    uint64_t usedBytes = ComputeUsedXisoBytes(disc, rootSector, rootSize, rawPartBytes);
    delete disc;

    uint64_t totalBlocks = (usedBytes + BLOCK_SIZE - 1) / BLOCK_SIZE;
    if (totalBlocks == 0) totalBlocks = 1;
    if (totalBlocks > streamedBlocks) totalBlocks = streamedBlocks;
    uint32_t partCount = (uint32_t)((totalBlocks + DATA_BLOCKS_PER_PART - 1) / DATA_BLOCKS_PER_PART);
    if (partCount == 0) partCount = 1;
    if (partCount > streamedParts) partCount = streamedParts;

    for (uint32_t dp = partCount; dp < streamedParts; ++dp) {
        char delPath[512]; _snprintf(delPath, sizeof(delPath), "%s\\Data%04u", stageDataDir.c_str(), dp);
        DeleteFileA(delPath);
    }

    if (totalBlocks < streamedBlocks) {
        uint32_t lastPart = partCount - 1;
        uint64_t blocksInLastPart = totalBlocks - (uint64_t)lastPart * DATA_BLOCKS_PER_PART;
        uint32_t subsInLastPart = (uint32_t)((blocksInLastPart + BLOCKS_PER_SUBTABLE - 1) / BLOCKS_PER_SUBTABLE);
        uint32_t lastSubIdx = subsInLastPart - 1;
        uint32_t blocksInLastSub = (uint32_t)(blocksInLastPart - (uint64_t)lastSubIdx * BLOCKS_PER_SUBTABLE);

        char lastPath[512]; _snprintf(lastPath, sizeof(lastPath), "%s\\Data%04u", stageDataDir.c_str(), lastPart);
        HANDLE hLast = CreateFileA(lastPath, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hLast == INVALID_HANDLE_VALUE) { DeletePathRecursive(stageDataDir.c_str()); return 1; }

        if (blocksInLastSub < BLOCKS_PER_SUBTABLE) {
            uint64_t subHdrPhys = (1ULL + (uint64_t)lastSubIdx * (1ULL + BLOCKS_PER_SUBTABLE)) * BLOCK_SIZE;
            uint8_t subBlk[4096];
            LARGE_INTEGER li; li.QuadPart = (LONGLONG)subHdrPhys;
            SetFilePointerEx(hLast, li, NULL, FILE_BEGIN);
            DWORD rb = 0, wb = 0;
            if (ReadFile(hLast, subBlk, 4096, &rb, NULL) && rb == 4096) {
                memset(subBlk + (size_t)blocksInLastSub * 20, 0, 4096 - (size_t)blocksInLastSub * 20);
                SetFilePointerEx(hLast, li, NULL, FILE_BEGIN);
                WriteFile(hLast, subBlk, 4096, &wb, NULL);
            }
        }

        uint64_t newFileLen = (1ULL + (uint64_t)subsInLastPart + blocksInLastPart) * BLOCK_SIZE;
        LARGE_INTEGER liEnd; liEnd.QuadPart = (LONGLONG)newFileLen;
        SetFilePointerEx(hLast, liEnd, NULL, FILE_BEGIN);
        SetEndOfFile(hLast);

        uint8_t newMht[4096]; memset(newMht, 0, sizeof(newMht));
        uint8_t tmpSub[4096];
        for (uint32_t s = 0; s < subsInLastPart; ++s) {
            uint64_t subPhys = (1ULL + (uint64_t)s * (1ULL + BLOCKS_PER_SUBTABLE)) * BLOCK_SIZE;
            LARGE_INTEGER liSub; liSub.QuadPart = (LONGLONG)subPhys;
            SetFilePointerEx(hLast, liSub, NULL, FILE_BEGIN);
            DWORD rb = 0;
            if (ReadFile(hLast, tmpSub, 4096, &rb, NULL) && rb == 4096)
                ComputeSha1(tmpSub, 4096, newMht + (size_t)s * 20);
        }
        memcpy(&allMhts[(size_t)lastPart * (size_t)BLOCK_SIZE], newMht, (size_t)BLOCK_SIZE);
        LARGE_INTEGER liZero; liZero.QuadPart = 0;
        SetFilePointerEx(hLast, liZero, NULL, FILE_BEGIN);
        DWORD wMht = 0; WriteFile(hLast, newMht, 4096, &wMht, NULL);
        CloseHandle(hLast);
        if (logFn && streamedParts > partCount)
            logFn("  Trimmed unused padding: %u -> %u parts (%.1f MB)\n", streamedParts, partCount, (double)(totalBlocks * BLOCK_SIZE) / (1024.0 * 1024.0));
    }

    uint64_t totalContainerBytes = 0;
    for (uint32_t p = 0; p < partCount; ++p) {
        uint64_t pStart = (uint64_t)p * DATA_BLOCKS_PER_PART;
        uint64_t bHere = std::min<uint64_t>(DATA_BLOCKS_PER_PART, totalBlocks - pStart);
        uint32_t sHere = (uint32_t)((bHere + BLOCKS_PER_SUBTABLE - 1) / BLOCKS_PER_SUBTABLE);
        totalContainerBytes += (1ULL + sHere + bHere) * BLOCK_SIZE;
    }

    uint8_t nextMhtSha1[20]; memset(nextMhtSha1, 0, sizeof(nextMhtSha1));
    for (int p = (int)partCount - 1; p >= 0; --p) {
        uint8_t *mhtPtr = &allMhts[(size_t)p * (size_t)BLOCK_SIZE];
        if (p + 1 < (int)partCount) {
            memcpy(mhtPtr + 203 * 20, nextMhtSha1, 20);
            char partPath[512]; _snprintf(partPath, sizeof(partPath), "%s\\Data%04d", stageDataDir.c_str(), p);
            HANDLE hUpd = CreateFileA(partPath, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (hUpd != INVALID_HANDLE_VALUE) { DWORD wUpd = 0; WriteFile(hUpd, mhtPtr, (DWORD)BLOCK_SIZE, &wUpd, NULL); CloseHandle(hUpd); }
        }
        ComputeSha1(mhtPtr, (size_t)BLOCK_SIZE, nextMhtSha1);
    }
    uint8_t topHash[20]; memcpy(topHash, nextMhtSha1, 20);

    std::vector<wchar_t> cleanWV(128, 0); wchar_t *cleanW = &cleanWV.front(); int cwIdx = 0;
    for (int i = 0; i < 127 && meta.titleName[i]; ++i) {
        wchar_t wc = meta.titleName[i];
        if (wc == 0x2122 || wc == 0x00AE || wc == 0x00A9) continue;
        cleanW[cwIdx++] = (wc >= 32 && wc < 0xD800) ? wc : L' ';
    }
    while (cwIdx > 0 && cleanW[cwIdx - 1] == L' ') cleanW[--cwIdx] = 0;
    if (!IsValidTitleCandidate(cleanW)) { cwIdx = 0; memset(cleanW, 0, 128 * sizeof(wchar_t)); }
    if (cwIdx == 0 && fallbackTitle) {
        CleanFallbackTitleToWchar(fallbackTitle, cleanW, cwIdx);
    }
    if (cwIdx == 0) wcscpy(cleanW, L"Xbox Game");
    memcpy(meta.titleName, cleanW, 128 * sizeof(wchar_t));

    char tidHex[16] = {0}, midHex[40] = {0}, dispTitle[128] = {0};
    for (int ti = 0; ti < 127 && meta.titleName[ti]; ++ti) dispTitle[ti] = (meta.titleName[ti] >= 32 && meta.titleName[ti] < 127) ? (char)meta.titleName[ti] : ' ';
    if (!dispTitle[0]) strncpy(dispTitle, "Xbox Game", 127);
    _snprintf(tidHex, sizeof(tidHex), "%08X", meta.titleId);
    for (int mi = 0; mi < 16; ++mi) _snprintf(midHex + mi * 2, 3, "%02X", meta.mediaId[mi]);

    char godDir[512], dataDir[512], hdrPath[512];
    _snprintf(godDir, sizeof(godDir), "%s\\%s\\%s", cleanRoot.c_str(), tidHex, isXbe ? "00005000" : "00007000");
    _snprintf(dataDir, sizeof(dataDir), "%s\\%s.data", godDir, midHex);
    _snprintf(hdrPath, sizeof(hdrPath), "%s\\%s", godDir, midHex);

    if (logFn) logFn("Title: %s [%s] | Parts: %u\n", dispTitle, tidHex, partCount);
    ForceCreateDirectoryTree(godDir);
    DeletePathRecursive(dataDir);
    if (!MoveFileA(stageDataDir.c_str(), dataDir)) { DeletePathRecursive(stageDataDir.c_str()); return 1; }

    uint8_t *live = (uint8_t *)calloc(1, 0xB000);
    if (!live) return 1;
    memcpy(live, "LIVE", 4);
    for (int bOff = 0x04; bOff < 0x104; bOff += 32) memcpy(live + bOff, "ByromWasHereUnlockingYourGODGame", 32);
    live[0x237] = 0x01; live[0x23B] = 0x01; memset(live + 0x23C, 0xFF, 8); live[0x247] = 0x01;
    memset(live + 0x22C, 0xFF, 8);
    WriteBE32(live + 0x340, 0x0000AD0E);
    WriteBE32(live + 0x344, isXbe ? 0x00005000 : 0x00007000);
    WriteBE32(live + 0x348, 0x00000002);
    WriteBE64(live + 0x34C, 0ULL);
    uint32_t mId32 = *(uint32_t *)meta.mediaId;
    WriteBE32(live + 0x354, isXbe ? 0U : (mId32 ? mId32 : meta.titleId));
    WriteBE32(live + 0x360, meta.titleId);
    *(live + 0x366) = meta.discNum > 0 ? meta.discNum : 1;
    *(live + 0x367) = meta.totalDiscs > 0 ? meta.totalDiscs : 1;
    *(live + 0x379) = 0x24; *(live + 0x37A) = 0x05; *(live + 0x37B) = 0x05; *(live + 0x37C) = 0x11;
    memcpy(live + 0x37D, topHash, 20);
    *(live + 0x392) = (uint8_t)((totalBlocks >> 16) & 0xFF);
    *(live + 0x393) = (uint8_t)((totalBlocks >> 8) & 0xFF);
    *(live + 0x394) = (uint8_t)(totalBlocks & 0xFF);
    WriteBE32(live + 0x39D, partCount);
    WriteBE64(live + 0x3A1, totalContainerBytes);
    WriteBE32(live + 0x3A9, 0x00000001);

    if (meta.titleName[0] != 0) {
        memset(live + 0x411, 0, 0x900); memset(live + 0x1691, 0, 0x80);
        for (int k = 0; k < 63 && meta.titleName[k]; ++k) {
            uint16_t ch = (uint16_t)meta.titleName[k];
            live[0x411 + k * 2] = (uint8_t)(ch >> 8); live[0x411 + k * 2 + 1] = (uint8_t)(ch & 0xFF);
            live[0x1691 + k * 2] = (uint8_t)(ch >> 8); live[0x1691 + k * 2 + 1] = (uint8_t)(ch & 0xFF);
        }
    }
    ResolveAndWriteGodIconAndHash(live, 0xB000, nxeIconChunk, meta, NULL, 0, false, logFn);

    HANDLE hHdr = CreateFileA(hdrPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hHdr == INVALID_HANDLE_VALUE) { free(live); return 1; }
    DWORD hw = 0; WriteFile(hHdr, live, 0xB000, &hw, NULL); CloseHandle(hHdr); free(live);
    if (logFn) logFn("GOD Ready (Direct ZIP->GOD): %s\n", hdrPath);
    return 0;
}

static bool OmniParseXisoDirBuf(const uint8_t *table, uint32_t dirSize, std::vector<XisoDirEntry> &outEntries) {
    if (!table || dirSize == 0 || dirSize > 16 * 1024 * 1024) return false;
    std::vector<uint8_t> visited(dirSize / 4 + 2, 0);
    std::vector<uint32_t> stack;
    stack.push_back(0);
    while (!stack.empty()) {
        uint32_t off = stack.back(); stack.pop_back();
        if (off == 0xFFFF * 4 || off + 14 > dirSize || visited[off / 4]) continue;
        visited[off / 4] = 1;
        uint16_t left = Swap16(*(const uint16_t *)&table[off]);
        uint16_t right = Swap16(*(const uint16_t *)&table[off + 2]);
        uint32_t sec = Swap32(*(const uint32_t *)&table[off + 4]);
        uint32_t sz = Swap32(*(const uint32_t *)&table[off + 8]);
        uint8_t attr = table[off + 12];
        uint8_t nlen = table[off + 13];
        if (off + 14 + nlen > dirSize) continue;
        if (left != 0 && left != 0xFFFF) stack.push_back((uint32_t)left * 4);
        if (right != 0 && right != 0xFFFF) stack.push_back((uint32_t)right * 4);
        if (nlen > 0) {
            XisoDirEntry ent = { std::string((const char *)&table[off + 14], nlen), sec, sz, (attr & 0x10) != 0 };
            outEntries.push_back(ent);
        }
    }
    return true;
}

struct OmniPendingDir { uint64_t startByte; uint64_t endByte; std::string destDir; std::vector<uint8_t> buf; };
struct OmniPendingFile { uint64_t startByte; uint64_t endByte; std::string destPath; HANDLE hFile; };

struct OmniZipToFolderState {
    std::string outRoot;
    std::string dispName;
    GodLogCallback logFn;
    uint64_t isoTotalSize;
    bool partitionFound;
    uint64_t partitionOffset;
    uint64_t partCursor;
    bool outOfOrder;
    bool ioError;
    bool sawXbe;
    bool sawXex;
    uint64_t candOffsets[4];
    bool candChecked[4];
    uint8_t candSec32[4][32];
    std::vector<OmniPendingDir> pendingDirs;
    std::vector<OmniPendingFile> pendingFiles;
    uint32_t filesCompleted;
    uint64_t bytesExtracted;
    DWORD lastTick;

    OmniZipToFolderState()
        : logFn(NULL), isoTotalSize(0), partitionFound(false), partitionOffset(0), partCursor(0),
          outOfOrder(false), ioError(false), sawXbe(false), sawXex(false), filesCompleted(0), bytesExtracted(0), lastTick(0) {
        candOffsets[0] = 0ULL; candOffsets[1] = 0x02080000ULL; candOffsets[2] = 0x0FD90000ULL; candOffsets[3] = 0x18300000ULL;
        memset(candChecked, 0, sizeof(candChecked)); memset(candSec32, 0, sizeof(candSec32));
        lastTick = GetTickCount();
    }
    void CloseAllHandles() {
        for (size_t i = 0; i < pendingFiles.size(); ++i)
            if (pendingFiles[i].hFile != INVALID_HANDLE_VALUE) { CloseHandle(pendingFiles[i].hFile); pendingFiles[i].hFile = INVALID_HANDLE_VALUE; }
    }
    void QueueDirectory(uint32_t sector, uint32_t size, const std::string &destDir) {
        ForceCreateDirectoryTree(destDir.c_str());
        if (size == 0) return;
        if (size > 16 * 1024 * 1024) { outOfOrder = true; return; }
        uint64_t sByte = (uint64_t)sector * SECTOR_SIZE;
        if (sByte < partCursor) { outOfOrder = true; return; }
        OmniPendingDir d; d.startByte = sByte; d.endByte = sByte + (uint64_t)size; d.destDir = destDir; d.buf.resize(size, 0);
        pendingDirs.push_back(d);
    }
    void QueueFile(uint32_t sector, uint32_t size, const std::string &destPath) {
        if (size == 0) {
            HANDLE hEmpty = CreateFileA(destPath.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            if (hEmpty == INVALID_HANDLE_VALUE) { ioError = true; return; }
            CloseHandle(hEmpty); filesCompleted++; return;
        }
        uint64_t sByte = (uint64_t)sector * SECTOR_SIZE;
        if (sByte < partCursor) { outOfOrder = true; return; }
        OmniPendingFile f; f.startByte = sByte; f.endByte = sByte + (uint64_t)size; f.destPath = destPath; f.hFile = INVALID_HANDLE_VALUE;
        pendingFiles.push_back(f);
    }
    bool FeedPartitionSlice(uint64_t sliceStart, const uint8_t *data, size_t len) {
        if (len == 0) return true;
        uint64_t sliceEnd = sliceStart + (uint64_t)len;
        partCursor = sliceStart;
        for (size_t i = 0; i < pendingDirs.size(); ) {
            OmniPendingDir &d = pendingDirs[i];
            if (sliceStart < d.endByte && sliceEnd > d.startByte) {
                uint64_t ovStart = (sliceStart > d.startByte) ? sliceStart : d.startByte;
                uint64_t ovEnd = (sliceEnd < d.endByte) ? sliceEnd : d.endByte;
                memcpy(&d.buf[(size_t)(ovStart - d.startByte)], data + (size_t)(ovStart - sliceStart), (size_t)(ovEnd - ovStart));
            }
            if (sliceEnd >= d.endByte) {
                std::vector<XisoDirEntry> entries;
                std::string curDir = d.destDir;
                uint64_t dirEndPos = d.endByte;
                bool parsed = OmniParseXisoDirBuf(&d.buf[0], (uint32_t)d.buf.size(), entries);
                pendingDirs.erase(pendingDirs.begin() + i);
                if (!parsed) { outOfOrder = true; return false; }
                partCursor = dirEndPos;
                for (size_t e = 0; e < entries.size(); ++e) {
                    if (_stricmp(entries[e].name.c_str(), "$SystemUpdate") == 0 || _stricmp(entries[e].name.c_str(), "$$ystemUpdate") == 0) continue;
                    if (!entries[e].isDir) {
                        if (_stricmp(entries[e].name.c_str(), "default.xex") == 0) sawXex = true;
                        else if (_stricmp(entries[e].name.c_str(), "default.xbe") == 0) sawXbe = true;
                    }
                    std::string childPath = curDir + "\\" + entries[e].name;
                    if (entries[e].isDir) QueueDirectory(entries[e].sector, entries[e].size, childPath);
                    else QueueFile(entries[e].sector, entries[e].size, childPath);
                    if (outOfOrder || ioError) return false;
                }
                continue;
            }
            ++i;
        }
        for (size_t i = 0; i < pendingFiles.size(); ) {
            OmniPendingFile &f = pendingFiles[i];
            if (sliceStart < f.endByte && sliceEnd > f.startByte) {
                if (f.hFile == INVALID_HANDLE_VALUE) {
                    f.hFile = CreateFileA(f.destPath.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
                    if (f.hFile == INVALID_HANDLE_VALUE) { ioError = true; return false; }
                }
                uint64_t ovStart = (sliceStart > f.startByte) ? sliceStart : f.startByte;
                uint64_t ovEnd = (sliceEnd < f.endByte) ? sliceEnd : f.endByte;
                size_t copyLen = (size_t)(ovEnd - ovStart);
                DWORD wb = 0;
                if (!WriteFile(f.hFile, data + (size_t)(ovStart - sliceStart), (DWORD)copyLen, &wb, NULL) || wb != (DWORD)copyLen) {
                    ioError = true; return false;
                }
                bytesExtracted += wb;
            }
            if (sliceEnd >= f.endByte) {
                if (f.hFile != INVALID_HANDLE_VALUE) { CloseHandle(f.hFile); f.hFile = INVALID_HANDLE_VALUE; }
                filesCompleted++;
                pendingFiles.erase(pendingFiles.begin() + i);
                continue;
            }
            ++i;
        }
        partCursor = sliceEnd;
        DWORD now = GetTickCount();
        if (logFn && (now - lastTick >= 750)) {
            lastTick = now;
            uint64_t expectedPart = (isoTotalSize > partitionOffset) ? (isoTotalSize - partitionOffset) : partCursor;
            unsigned int pct = expectedPart > 0 ? (unsigned int)((partCursor * 100ULL) / expectedPart) : 100;
            if (pct > 100) pct = 100;
            logFn("ZIP->Folder [%s]: %u%% (%.1f / %.1f MB) [%u files]\n",
                  dispName.c_str(), pct, partCursor / (1024.0 * 1024.0), expectedPart / (1024.0 * 1024.0), filesCompleted);
        }
        return true;
    }
};

static size_t OmniZipToFolderWriteCb(void *opaque, mz_uint64 fileOfs, const void *buf, size_t n) {
    OmniZipToFolderState *st = (OmniZipToFolderState *)opaque;
    if (!st || st->ioError || st->outOfOrder) return 0;
    const uint8_t *src = (const uint8_t *)buf;
    uint64_t chunkStart = (uint64_t)fileOfs, chunkEnd = chunkStart + (uint64_t)n;
    if (!st->partitionFound) {
        for (int i = 0; i < 4; ++i) {
            if (st->candChecked[i]) continue;
            uint64_t cOff = st->candOffsets[i];
            uint64_t s32Start = cOff + 32ULL * SECTOR_SIZE, s32End = s32Start + 28ULL;
            if (chunkStart < s32End && chunkEnd > s32Start) {
                uint64_t ovStart = (chunkStart > s32Start) ? chunkStart : s32Start;
                uint64_t ovEnd = (chunkEnd < s32End) ? chunkEnd : s32End;
                memcpy(st->candSec32[i] + (size_t)(ovStart - s32Start), src + (size_t)(ovStart - chunkStart), (size_t)(ovEnd - ovStart));
            }
            if (chunkEnd >= s32End) {
                st->candChecked[i] = true;
                if (memcmp(st->candSec32[i], "MICROSOFT*XBOX*MEDIA", 20) == 0) {
                    uint32_t rootSector = Swap32(*(uint32_t *)(st->candSec32[i] + 20));
                    uint32_t rootSize = Swap32(*(uint32_t *)(st->candSec32[i] + 24));
                    st->partitionFound = true;
                    st->partitionOffset = cOff;
                    st->partCursor = 32ULL * SECTOR_SIZE + 28ULL;
                    if (st->logFn) st->logFn("  Direct ZIP->Folder: Detected XISO partition at 0x%I64X (skipping temp ISO!)\n", cOff);
                    st->QueueDirectory(rootSector, rootSize, st->outRoot);
                    if (st->outOfOrder || st->ioError) return 0;
                    if (chunkEnd > s32End) {
                        uint64_t remStart = (chunkStart > s32End) ? chunkStart : s32End;
                        size_t sliceOff = (size_t)(remStart - chunkStart);
                        if (!st->FeedPartitionSlice(remStart - cOff, src + sliceOff, n - sliceOff)) return 0;
                    }
                    break;
                }
            }
        }
    } else if (chunkEnd > st->partitionOffset) {
        if (!st->FeedPartitionSlice(chunkStart - st->partitionOffset, src, n)) return 0;
    }
    return n;
}

int ConvertZipToFolderDirect(const char *zipPath, const char *driveRoot, const char *gamesDirName, const char *xgamesDirName, const char *fallbackTitle, GodLogCallback logFn) {
    if (!zipPath || !driveRoot) return 2;
    OmniSplitZipReader input;
    if (!input.Open(zipPath)) return 2;

    mz_zip_archive zip;
    memset(&zip, 0, sizeof(zip));
    zip.m_pRead = OmniZipSplitReadCb;
    zip.m_pIO_opaque = &input;
    if (!mz_zip_reader_init(&zip, (mz_uint64)input.Size(), 0)) { input.Close(); return 2; }

    mz_uint count = mz_zip_reader_get_num_files(&zip);
    int isoEntryIdx = -1, isoCount = 0;
    mz_zip_archive_file_stat isoStat;
    memset(&isoStat, 0, sizeof(isoStat));
    for (mz_uint i = 0; i < count; ++i) {
        if (mz_zip_reader_is_file_a_directory(&zip, i)) continue;
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
        size_t nlen = strlen(st.m_filename);
        if (nlen > 4 && _stricmp(st.m_filename + nlen - 4, ".iso") == 0) {
            isoCount++; isoEntryIdx = (int)i; isoStat = st;
        }
    }
    if (isoCount != 1 || isoEntryIdx < 0 || isoStat.m_uncomp_size < 64ULL * SECTOR_SIZE || isoStat.m_is_encrypted) {
        mz_zip_reader_end(&zip); input.Close(); return 2;
    }

    std::string drv = driveRoot;
    if (!drv.empty() && drv[drv.size() - 1] != '\\') drv += "\\";
    std::string stageDir = drv + "_omni_zipfld_stage";
    DeletePathRecursive(stageDir.c_str());
    ForceCreateDirectoryTree(stageDir.c_str());

    OmniZipToFolderState st;
    st.outRoot = stageDir;
    st.dispName = (fallbackTitle && *fallbackTitle) ? fallbackTitle : isoStat.m_filename;
    st.logFn = logFn;
    st.isoTotalSize = (uint64_t)isoStat.m_uncomp_size;

    if (logFn) logFn("Direct ZIP->Folder streaming: %s (%.1f MB ISO)\n", isoStat.m_filename, (double)isoStat.m_uncomp_size / (1024.0 * 1024.0));
    bool okExtract = mz_zip_reader_extract_to_callback(&zip, (mz_uint)isoEntryIdx, OmniZipToFolderWriteCb, &st, 0) != 0;
    st.CloseAllHandles();
    mz_zip_reader_end(&zip);
    input.Close();

    if (!st.partitionFound || st.outOfOrder) {
        if (logFn) logFn("  Direct ZIP->Folder: %s; falling back...\n", st.outOfOrder ? "Out-of-order XISO layout" : "Standard XISO header not detected");
        DeletePathRecursive(stageDir.c_str());
        return 2;
    }
    if (!okExtract || st.ioError || !st.pendingDirs.empty() || !st.pendingFiles.empty()) {
        DeletePathRecursive(stageDir.c_str());
        return 1;
    }

    bool isOg = (st.sawXbe && !st.sawXex) || (st.partitionOffset == 0x18300000ULL);
    const char *parentDir = isOg ? (xgamesDirName && *xgamesDirName ? xgamesDirName : "XGAMES")
                                 : (gamesDirName && *gamesDirName ? gamesDirName : "GAMES");
    std::string cleanFolder = SanitizeFolderName(fallbackTitle && *fallbackTitle ? fallbackTitle : isoStat.m_filename);
    std::string finalParent = drv + parentDir;
    std::string finalDir = finalParent + "\\" + cleanFolder;
    ForceCreateDirectoryTree(finalParent.c_str());
    DeletePathRecursive(finalDir.c_str());
    if (!MoveFileA(stageDir.c_str(), finalDir.c_str())) {
        DeletePathRecursive(stageDir.c_str());
        return 1;
    }

    if (logFn) logFn("Direct ZIP->Folder Ready: %s (%u files, %.1f MB)\n",
                     finalDir.c_str(), st.filesCompleted, (double)st.bytesExtracted / (1024.0 * 1024.0));
    return 0;
}
