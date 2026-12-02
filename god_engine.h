#ifndef GOD_ENGINE_H
#define GOD_ENGINE_H
typedef void (*GodLogCallback)(const char *fmt, ...);
enum OutputFormatMode { OUT_MODE_GOD = 0, OUT_MODE_FOLDER = 1, OUT_MODE_ISO = 2 };
void ForceCreateDirectoryTree(const char *path);
bool DeletePathRecursive(const char *path);
int ConvertToGodStandalone(const char *sourcePath, const char *contentRoot, const char *fallbackTitle, GodLogCallback logFn);
int PatchGodStorageIcon(const char *hdrPath, GodLogCallback logFn);
int PatchGodStorageIconEx(const char *hdrPath, const char *overrideTitle, GodLogCallback logFn);
struct GodIconChoice {
    char label[128];
    unsigned char png[32768];
    unsigned int pngLen;
};
int CollectGodIconCandidates(const char *hdrPath, GodIconChoice *outChoices, int maxChoices);

int CollectGodIconCandidatesEx(const char *hdrPath, GodIconChoice *outChoices, int maxChoices, int forceSaveScan);
int ClearGodStorageIcon(const char *hdrPath, GodLogCallback logFn);
int PatchGodStorageIconWithOptions(const char *hdrPath, const char *overrideTitle, const unsigned char *chosenPng, unsigned int chosenPngLen, GodLogCallback logFn);
int ClearGodStorageIcon(const char *hdrPath, GodLogCallback logFn);
int PatchGodStorageIconWithOptions(const char *hdrPath, const char *overrideTitle, const unsigned char *chosenPng, unsigned int chosenPngLen, GodLogCallback logFn);
int ConvertUniversal(const char *sourcePath, const char *driveRoot, int outMode, const char *gamesDirName, const char *xgamesDirName, const char *isosDirName, const char *fallbackTitle, GodLogCallback logFn);

void CleanupStagedIconTempFiles(void);
bool StageIconCandidateToTemp(int slotIdx, const unsigned char *pngBytes, unsigned int pngLen, char *outTempPath, unsigned int outTempPathCap);
int LoadStagedIconFromTemp(const char *tempPath, unsigned char *outPng, unsigned int maxPngLen);
#endif

