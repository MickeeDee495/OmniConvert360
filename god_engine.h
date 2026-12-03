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
int ConvertUniversal(const char *sourcePath, const char *driveRoot, int outMode, const char *gamesDirName, const char *xgamesDirName, const char *isosDirName, const char *fallbackTitle, GodLogCallback logFn);

struct GodHeaderAuditInfo {
    char magic[8];
    unsigned int titleId;
    unsigned int mediaId;
    unsigned int contentType;
    unsigned int discNum;
    unsigned int totalDiscs;
    unsigned int execTitleId;
    unsigned int execMediaId;
    unsigned int execDiscNum;
    unsigned int execTotalDiscs;
    int execFound;
    int execIsXbe;
    char execName[32];
    char displayName[128];
    char titleName[128];
    unsigned int icon1Size;
    unsigned int icon2Size;
    int sha1Valid;
    int licenseUnlocked;
    unsigned int partCountHeader;
    unsigned int partCountFound;
    int topHashValid;
    int hasBackup;
};
int InspectGodHeader(const char *hdrPath, GodHeaderAuditInfo *outInfo);
int PatchGodTitleOnly(const char *hdrPath, const char *newTitle, int applyToSiblingDiscs, GodLogCallback logFn);
int PatchGodIconOnly(const char *hdrPath, const unsigned char *pngBytes, unsigned int pngLen, GodLogCallback logFn);
int PatchGodDiscInfo(const char *hdrPath, int discNum, int totalDiscs, GodLogCallback logFn);
int PatchGodIdsAndType(const char *hdrPath, GodLogCallback logFn);
int RepairGodSha1AndSvodHeader(const char *hdrPath, GodLogCallback logFn);
int UnlockGodLicenseHeader(const char *hdrPath, GodLogCallback logFn);
int BackupGodHeaderToAppDir(const char *hdrPath, char *outBakPath, unsigned int cap, GodLogCallback logFn);
int RestoreGodHeaderFromAppDir(const char *hdrPath, GodLogCallback logFn);
int HasGodHeaderBackup(const char *hdrPath);
int DeleteGodHeaderBackup(const char *hdrPath, GodLogCallback logFn);
int VerifyGodFullIntegrity(const char *hdrPath, GodLogCallback logFn);
bool ExtractFolderGameTitle(const char *folderPath, char *outTitle, unsigned int outCap, int *outIsXbe);
// Returns: 0=360 Game, 1=OG Game, 2=DLC/XBLA/TU, 3=360 Save, 4=OG Save
int DetectSourceCategory(const char *sourcePath);

void CleanupStagedIconTempFiles(void);
bool StageIconCandidateToTemp(int slotIdx, const unsigned char *pngBytes, unsigned int pngLen, char *outTempPath, unsigned int outTempPathCap);
int LoadStagedIconFromTemp(const char *tempPath, unsigned char *outPng, unsigned int maxPngLen);

// Direct single-pass streaming ZIP (.zip or .zip.001) -> GOD / Folder (skips 7.3 GiB temp ISO).
// Returns: 0 = success, 2 = not eligible / out-of-order (caller falls back), 1 = error.
int ConvertZipToGodDirect(const char *zipPath, const char *driveRoot, const char *fallbackTitle, GodLogCallback logFn);
int ConvertZipToFolderDirect(const char *zipPath, const char *driveRoot, const char *gamesDirName, const char *xgamesDirName, const char *fallbackTitle, GodLogCallback logFn);
#endif

