#ifndef QUEUE_PERSIST_H
#define QUEUE_PERSIST_H

#define QUEUE_STATE_FILE "game:\\queue_state.txt"
#define SETTINGS_INI_FILE "game:\\settings.ini"

struct AppFolders {
    std::string gamesDir;
    std::string xgamesDir;
    std::string isosDir;
    std::string zipsDir;
    std::string savesDir;
};

static void LoadAppFolders(AppFolders &cfg) {
    cfg.gamesDir = "GAMES";
    cfg.xgamesDir = "XGAMES";
    cfg.isosDir = "ISOS";
    cfg.zipsDir = "ZIPS";
    cfg.savesDir = "SAVES";
    FILE *f = fopen(SETTINGS_INI_FILE, "r");
    if (!f) {
        f = fopen(SETTINGS_INI_FILE, "w");
        if (f) { fprintf(f, "GAMES_DIR=GAMES\nXGAMES_DIR=XGAMES\nISOS_DIR=ISOS\nZIPS_DIR=ZIPS\nSAVES_DIR=SAVES\n"); fclose(f); }
        return;
    }
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, "GAMES_DIR=", 10) == 0 && line[10]) cfg.gamesDir = line + 10;
        else if (strncmp(line, "XGAMES_DIR=", 11) == 0 && line[11]) cfg.xgamesDir = line + 11;
        else if (strncmp(line, "ISOS_DIR=", 9) == 0 && line[9]) cfg.isosDir = line + 9;
        else if (strncmp(line, "ZIPS_DIR=", 9) == 0 && line[9]) cfg.zipsDir = line + 9;
        else if (strncmp(line, "SAVES_DIR=", 10) == 0 && line[10]) cfg.savesDir = line + 10;
    }
    fclose(f);
}

static void SaveAppFolders(const AppFolders &cfg) {
    FILE *f = fopen(SETTINGS_INI_FILE, "w");
    if (f) { fprintf(f, "GAMES_DIR=%s\nXGAMES_DIR=%s\nISOS_DIR=%s\nZIPS_DIR=%s\nSAVES_DIR=%s\n", cfg.gamesDir.c_str(), cfg.xgamesDir.c_str(), cfg.isosDir.c_str(), cfg.zipsDir.c_str(), cfg.savesDir.c_str()); fclose(f); }
}

static void WriteQueueStateFile(const std::vector<QueueItem> &queue, const std::vector<bool> &completed, const char *destDrive, int outMode) {
    FILE *f = fopen(QUEUE_STATE_FILE, "w");
    if (!f) return;
    fprintf(f, "%d|%s\n", outMode, destDrive);
    for (size_t i = 0; i < queue.size(); ++i) {
        int m = (queue[i].itemMode >= 0) ? queue[i].itemMode : outMode;
        fprintf(f, "%d|%d|%d|%s|%s\n", completed[i] ? 1 : 0, queue[i].deleteAfter ? 1 : 0, m, queue[i].sourcePath.c_str(), queue[i].displayName.c_str());
    }
    fclose(f);
}

static bool LoadSavedQueue(std::vector<QueueItem> &outQueue, std::vector<bool> &outCompleted, std::string &outDestDrive, int &outMode) {
    FILE *f = fopen(QUEUE_STATE_FILE, "r");
    if (!f) return false;
    char line[1024];
    if (!fgets(line, sizeof(line), f)) { fclose(f); return false; }
    line[strcspn(line, "\r\n")] = '\0';
    char *sep = strchr(line, '|');
    if (sep) { *sep++ = '\0'; outMode = atoi(line); outDestDrive = sep; }
    else { outMode = 0; outDestDrive = "Hdd1:\\"; }
    bool hasPending = false;
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *p1 = strchr(line, '|'); if (!p1) continue; *p1++ = '\0';
        char *p2 = strchr(p1, '|'); if (!p2) continue; *p2++ = '\0';
        char *p3 = strchr(p2, '|'); if (!p3) continue; *p3++ = '\0';
        char *p4 = strchr(p3, '|');
        bool done = atoi(line) == 1;
        QueueItem qi;
        qi.deleteAfter = atoi(p1) == 1;
        if (p4) {
            *p4++ = '\0';
            qi.itemMode = atoi(p2);
            qi.sourcePath = p3;
            qi.displayName = p4;
        } else {
            qi.itemMode = outMode;
            qi.sourcePath = p2;
            qi.displayName = p3;
        }
        outQueue.push_back(qi); outCompleted.push_back(done);
        if (!done) hasPending = true;
    }
    fclose(f);
    if (!hasPending) { DeleteFileA(QUEUE_STATE_FILE); return false; }
    return true;
}

static std::string StripArchiveOrIsoExt(const std::string &name) {
    std::string s = name;
    static const char *exts[] = { ".zip.001", ".7z.001", ".rar.001", ".iso.001", ".iso.000", ".iso.00", ".xiso", ".iso", ".zip", ".z01", ".7z", ".rar" };
    for (int i = 0; i < 12; ++i) {
        size_t elen = strlen(exts[i]);
        if (s.size() > elen && _stricmp(s.c_str() + s.size() - elen, exts[i]) == 0) {
            s.resize(s.size() - elen);
            break;
        }
    }
    return s.empty() ? "Xbox_Game" : s;
}

static std::string FindExtractedSourceInDir(const std::string &dir) {
    std::string pat = dir + "\\*";
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return dir;
    std::string foundIso, foundGod, foundStfs, foundSubDir;
    int fileCount = 0, dirCount = 0;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        std::string child = dir + "\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            dirCount++;
            if (foundSubDir.empty()) foundSubDir = child;
        } else {
            fileCount++;
            size_t len = strlen(fd.cFileName);
            if (_stricmp(fd.cFileName, "default.xex") == 0 || _stricmp(fd.cFileName, "default.xbe") == 0) {
                FindClose(h);
                return dir;
            }
            if ((len > 4 && _stricmp(fd.cFileName + len - 4, ".iso") == 0) ||
                (len > 5 && _stricmp(fd.cFileName + len - 5, ".xiso") == 0) ||
                (len > 8 && _stricmp(fd.cFileName + len - 8, ".iso.001") == 0) ||
                (len > 8 && _stricmp(fd.cFileName + len - 8, ".iso.000") == 0) ||
                (len > 7 && _stricmp(fd.cFileName + len - 7, ".iso.00") == 0)) {
                foundIso = child;
            } else if (fd.nFileSizeHigh == 0 && (fd.nFileSizeLow == 0xB000 || fd.nFileSizeLow == 0xA000) &&
                       GetFileAttributesA((child + ".data").c_str()) != INVALID_FILE_ATTRIBUTES) {
                foundGod = child;
            } else if (foundStfs.empty() && (fd.nFileSizeHigh > 0 || fd.nFileSizeLow >= 0x400)) {
                FILE *sf = fopen(child.c_str(), "rb");
                if (sf) {
                    char mag[4] = {0};
                    if (fread(mag, 1, 4, sf) == 4 && (memcmp(mag, "CON ", 4) == 0 || memcmp(mag, "LIVE", 4) == 0 || memcmp(mag, "PIRS", 4) == 0)) {
                        foundStfs = child;
                    }
                    fclose(sf);
                }
            }
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (!foundIso.empty()) return foundIso;
    if (!foundGod.empty()) return foundGod;
    if (!foundStfs.empty()) return foundStfs;
    if (fileCount == 0 && dirCount == 1 && !foundSubDir.empty()) return FindExtractedSourceInDir(foundSubDir);
    return dir;
}

static std::string SanitizeFatxZipBaseName(const std::string &in) {
    std::string out;
    for (size_t i = 0; i < in.size(); ++i) {
        unsigned char c = (unsigned char)in[i];
        if (c < 32 || c >= 127) continue;
        if (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            if (!out.empty() && out[out.size() - 1] != ' ') out += ' ';
            continue;
        }
        if (c == ' ' && !out.empty() && out[out.size() - 1] == ' ') continue;
        out += (char)c;
    }
    while (!out.empty() && (out[out.size() - 1] == ' ' || out[out.size() - 1] == '.' || out[out.size() - 1] == '(' || out[out.size() - 1] == '-')) out.resize(out.size() - 1);
    if (out.size() > 34) {
        out.resize(34);
        while (!out.empty() && (out[out.size() - 1] == ' ' || out[out.size() - 1] == '.' || out[out.size() - 1] == '(' || out[out.size() - 1] == '-')) out.resize(out.size() - 1);
    }
    return out.empty() ? std::string("Archive") : out;
}

static std::string GetRoutedZipOutDir(const std::string &drv, const AppFolders &cfg, const std::string &srcPath) {
    int cat = DetectSourceCategory(srcPath.c_str());
    if (cat == 1) return drv + cfg.zipsDir + "\\OG";
    if (cat == 2) return drv + cfg.zipsDir + "\\DLC";
    if (cat == 3) return drv + cfg.savesDir + "\\360";
    if (cat == 4) return drv + cfg.savesDir + "\\OG";
    return drv + cfg.zipsDir + "\\360";
}

static void ExecuteConversionBatch(const std::vector<QueueItem> &queue, std::vector<bool> &completed, const char *destDrive, int outMode, const AppFolders &cfg) {
    WriteQueueStateFile(queue, completed, destDrive, outMode);
    std::string drv = destDrive;
    if (!drv.empty() && drv[drv.size() - 1] != '\\') drv += "\\";
    bool allOk = true;
    for (size_t q = 0; q < queue.size(); ++q) {
        if (completed[q]) continue;
        int mode = (queue[q].itemMode >= 0) ? queue[q].itemMode : outMode;
        ClearScreen();
        ULARGE_INTEGER freeAvail = {0}, totalBytes = {0}, totalFree = {0};
        if (mode != 4 && GetDiskFreeSpaceExA(drv.c_str(), &freeAvail, &totalBytes, &totalFree)) {
            double freeGb = (double)freeAvail.QuadPart / (1024.0 * 1024.0 * 1024.0);
            LogPrintf("[%u/%u] Processing %s (Dest Free: %.2f GB)...\n\n", (unsigned int)(q + 1), (unsigned int)queue.size(), queue[q].displayName.c_str(), freeGb);
            if (freeAvail.QuadPart < 512ULL * 1024ULL * 1024ULL) {
                LogPrintf("\x8D" "WARNING: Very low free space on %s (%.2f GB)!\x9D" "\n\n", drv.c_str(), freeGb);
            }
        } else {
            LogPrintf("[%u/%u] Processing %s...\n\n", (unsigned int)(q + 1), (unsigned int)queue.size(), queue[q].displayName.c_str());
        }

        int rc = 1;
        if (mode == 4) {
            rc = PatchGodStorageIconWithOptions(queue[q].sourcePath.c_str(), queue[q].customTitle.empty() ? NULL : queue[q].customTitle.c_str(), queue[q].customPng.empty() ? NULL : &queue[q].customPng.front(), (unsigned int)queue[q].customPng.size(), LogPrintf);
        } else if (mode == 3) {
            std::string baseNm = SanitizeFatxZipBaseName(StripArchiveOrIsoExt(queue[q].displayName));
            if (_strnicmp(queue[q].sourcePath.c_str(), "Cdrom0:", 7) == 0) {
                std::string tmpDir = drv + "omni_cd_tmp";
                DeletePathRecursive(tmpDir.c_str());
                LogPrintf("Ripping optical disc (Cdrom0:) before packing Multi-Part ZIP...\n");
                if (ConvertUniversal(queue[q].sourcePath.c_str(), destDrive, OUT_MODE_ISO, cfg.gamesDir.c_str(), cfg.xgamesDir.c_str(), "omni_cd_tmp", baseNm.c_str(), LogPrintf) == 0) {
                    std::string rippedSrc = FindExtractedSourceInDir(tmpDir);
                    const char *rnm = strrchr(rippedSrc.c_str(), '\\');
                    std::string zipName = SanitizeFatxZipBaseName(StripArchiveOrIsoExt(rnm ? (rnm + 1) : baseNm));
                    std::string zipOutDir = GetRoutedZipOutDir(drv, cfg, rippedSrc);
                    LogPrintf("Output ZIP folder: %s\n", zipOutDir.c_str());
                    rc = CreateMultipartZipFromPath(rippedSrc.c_str(), zipOutDir.c_str(), zipName.c_str(), LogPrintf) ? 0 : 1;
                }
                DeletePathRecursive(tmpDir.c_str());
            } else if (IsSupportedArchiveFile(queue[q].sourcePath.c_str())) {
                std::string tmpDir = drv + "omni_arc_tmp";
                DeletePathRecursive(tmpDir.c_str());
                LogPrintf("Extracting archive before repacking as Multi-Part ZIP...\n");
                if (ExtractArchiveToDir(queue[q].sourcePath.c_str(), tmpDir.c_str(), LogPrintf)) {
                    std::string innerSrc = FindExtractedSourceInDir(tmpDir);
                    std::string zipOutDir = GetRoutedZipOutDir(drv, cfg, innerSrc);
                    LogPrintf("Output ZIP folder: %s\n", zipOutDir.c_str());
                    rc = CreateMultipartZipFromPath(tmpDir.c_str(), zipOutDir.c_str(), baseNm.c_str(), LogPrintf) ? 0 : 1;
                }
                DeletePathRecursive(tmpDir.c_str());
            } else {
                std::string zipOutDir = GetRoutedZipOutDir(drv, cfg, queue[q].sourcePath);
                LogPrintf("Output ZIP folder: %s\n", zipOutDir.c_str());
                rc = CreateMultipartZipFromPath(queue[q].sourcePath.c_str(), zipOutDir.c_str(), baseNm.c_str(), LogPrintf) ? 0 : 1;
            }
        } else if (IsSupportedArchiveFile(queue[q].sourcePath.c_str())) {
            std::string baseNm = StripArchiveOrIsoExt(queue[q].displayName);
            std::string tmpDir = drv + "omni_arc_tmp";
            DeletePathRecursive(tmpDir.c_str());
            LogPrintf("Extracting archive to temp folder...\n");
            if (ExtractArchiveToDir(queue[q].sourcePath.c_str(), tmpDir.c_str(), LogPrintf)) {
                std::string innerSrc = FindExtractedSourceInDir(tmpDir);
                LogPrintf("Archive extracted -> converting %s...\n", innerSrc.c_str());
                rc = ConvertUniversal(innerSrc.c_str(), destDrive, mode, cfg.gamesDir.c_str(), cfg.xgamesDir.c_str(), cfg.isosDir.c_str(), baseNm.c_str(), LogPrintf);
                if (rc != 0 && mode == 1) {
                    std::string fallbackDir = drv + cfg.gamesDir + "\\" + SanitizeFatxZipBaseName(baseNm);
                    LogPrintf("Non-executable archive -> extracting directly to %s...\n", fallbackDir.c_str());
                    rc = ExtractArchiveToDir(queue[q].sourcePath.c_str(), fallbackDir.c_str(), LogPrintf) ? 0 : 1;
                }
            }
            DeletePathRecursive(tmpDir.c_str());
        } else {
            rc = ConvertUniversal(queue[q].sourcePath.c_str(), destDrive, mode, cfg.gamesDir.c_str(), cfg.xgamesDir.c_str(), cfg.isosDir.c_str(), queue[q].displayName.c_str(), LogPrintf);
        }

        if (rc == 0 || rc == 2) {
            if (rc == 0 && mode != 4 && queue[q].deleteAfter) DeletePathRecursive(queue[q].sourcePath.c_str());
            completed[q] = true;
            WriteQueueStateFile(queue, completed, destDrive, outMode);
        } else {
            allOk = false;
            LogPrintf("\n\x8D" "Error on item %u/%u (%s). Press A to continue...\x9D" "\n", (unsigned int)(q + 1), (unsigned int)queue.size(), queue[q].displayName.c_str());
            WaitButtonRelease(); XINPUT_STATE st;
            while (!(XInputGetState(0, &st) == ERROR_SUCCESS && (st.Gamepad.wButtons & XINPUT_GAMEPAD_A))) Sleep(50);
            WaitButtonRelease();
        }
    }
    if (allOk) DeleteFileA(QUEUE_STATE_FILE);
}
#endif




