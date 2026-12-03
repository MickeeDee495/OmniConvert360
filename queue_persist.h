#ifndef QUEUE_PERSIST_H
#define QUEUE_PERSIST_H

#define QUEUE_STATE_FILE       "game:\\queue_state.txt"
#define OMNI_RETRY_QUEUE_FILE  "game:\\omni_retry_queue.txt"
#define OMNI_FAILED_LOG_FILE   "game:\\omni_failed_log.txt"
#define SETTINGS_INI_FILE      "game:\\settings.ini"
#define OMNI_SPACE_GUARD_BYTES (10ULL * 1024ULL * 1024ULL * 1024ULL)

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

static bool IsZipArchivePath(const std::string &path) {
    size_t len = path.size();
    if (len > 4 && _stricmp(path.c_str() + len - 4, ".zip") == 0) return true;
    if (len > 8 && _stricmp(path.c_str() + len - 8, ".zip.001") == 0) return true;
    return false;
}

static std::string GetOmniItemTempDir(const std::string &drv, const std::string &itemId) {
    std::string id = itemId.empty() ? "n1" : itemId;
    return drv + "omni_tmp\\" + id;
}

static void SaveOmniRetryQueue(const std::vector<QueueItem> &items, const char *destDrive, int outMode) {
    if (items.empty()) { DeleteFileA(OMNI_RETRY_QUEUE_FILE); return; }
    FILE *f = fopen(OMNI_RETRY_QUEUE_FILE, "w");
    if (!f) return;
    fprintf(f, "%d|%s\n", outMode, destDrive);
    for (size_t i = 0; i < items.size(); ++i) {
        int m = (items[i].itemMode >= 0) ? items[i].itemMode : outMode;
        fprintf(f, "%d|%d|%s|%d|%s|%s\n",
                items[i].deleteAfter ? 1 : 0, m,
                items[i].itemId.empty() ? "n0" : items[i].itemId.c_str(),
                items[i].retryStage,
                items[i].sourcePath.c_str(),
                items[i].displayName.c_str());
    }
    fflush(f);
    fclose(f);
}

static bool LoadOmniRetryQueue(std::vector<QueueItem> &outItems, std::string &outDestDrive, int &outMode) {
    outItems.clear();
    FILE *f = fopen(OMNI_RETRY_QUEUE_FILE, "r");
    if (!f) return false;
    char line[1024];
    if (!fgets(line, sizeof(line), f)) { fclose(f); return false; }
    line[strcspn(line, "\r\n")] = '\0';
    char *sep = strchr(line, '|');
    if (sep) { *sep++ = '\0'; outMode = atoi(line); outDestDrive = sep; }
    else { outMode = 0; outDestDrive = "Hdd1:\\"; }
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *p1 = strchr(line, '|'); if (!p1) continue; *p1++ = '\0';
        char *p2 = strchr(p1, '|'); if (!p2) continue; *p2++ = '\0';
        char *p3 = strchr(p2, '|'); if (!p3) continue; *p3++ = '\0';
        char *p4 = strchr(p3, '|'); if (!p4) continue; *p4++ = '\0';
        char *p5 = strchr(p4, '|'); if (!p5) continue; *p5++ = '\0';
        QueueItem qi;
        qi.deleteAfter = atoi(line) == 1;
        qi.itemMode = atoi(p1);
        qi.itemId = p2;
        qi.retryStage = atoi(p3);
        qi.sourcePath = p4;
        qi.displayName = p5;
        outItems.push_back(qi);
    }
    fclose(f);
    if (outItems.empty()) { DeleteFileA(OMNI_RETRY_QUEUE_FILE); return false; }
    return true;
}

static void LogOmniPermanentFailure(const QueueItem &item, const char *reason) {
    FILE *f = fopen(OMNI_FAILED_LOG_FILE, "a");
    if (!f) return;
    fprintf(f, "[%s] %s | %s | %s\n",
            item.itemId.empty() ? "?" : item.itemId.c_str(),
            item.displayName.c_str(),
            item.sourcePath.c_str(),
            reason ? reason : "Failed after retries");
    fflush(f);
    fclose(f);
}

static void EnforceOmniSpaceGuard(const std::string &drv, std::vector<QueueItem> &retryItems, const char *destDrive, int outMode) {
    ULARGE_INTEGER freeAvail = {0}, totalBytes = {0}, totalFree = {0};
    if (!GetDiskFreeSpaceExA(drv.c_str(), &freeAvail, &totalBytes, &totalFree)) return;
    if (freeAvail.QuadPart >= OMNI_SPACE_GUARD_BYTES) return;
    bool changed = false;
    for (size_t i = 0; i < retryItems.size() && freeAvail.QuadPart < OMNI_SPACE_GUARD_BYTES; ++i) {
        if (retryItems[i].retryStage <= 1) {
            LogPrintf("[SPACE GUARD] Low free space on %s - purging temp for [%s] (promoted to fresh retry)\n",
                      drv.c_str(), retryItems[i].itemId.c_str());
            DeletePathRecursive(GetOmniItemTempDir(drv, retryItems[i].itemId).c_str());
            retryItems[i].retryStage = 2;
            changed = true;
            if (!GetDiskFreeSpaceExA(drv.c_str(), &freeAvail, &totalBytes, &totalFree)) break;
        }
    }
    if (changed) SaveOmniRetryQueue(retryItems, destDrive, outMode);
}

static int RunOmniSingleItem(const QueueItem &item, const std::string &drv, const char *destDrive, int mode, const AppFolders &cfg, bool keepTempOnReuse) {
    std::string tmpDir = GetOmniItemTempDir(drv, item.itemId);
    if (mode == 4) {
        return PatchGodStorageIconWithOptions(item.sourcePath.c_str(), item.customTitle.empty() ? NULL : item.customTitle.c_str(), item.customPng.empty() ? NULL : &item.customPng.front(), (unsigned int)item.customPng.size(), LogPrintf);
    } else if (mode == 3) {
        std::string baseNm = SanitizeFatxZipBaseName(StripArchiveOrIsoExt(item.displayName));
        if (_strnicmp(item.sourcePath.c_str(), "Cdrom0:", 7) == 0) {
            if (!keepTempOnReuse) DeletePathRecursive(tmpDir.c_str());
            ForceCreateDirectoryTree(tmpDir.c_str());
            LogPrintf("Ripping optical disc (Cdrom0:) before packing Multi-Part ZIP...\n");
            std::string relTmp = std::string("omni_tmp\\") + (item.itemId.empty() ? "n1" : item.itemId);
            if (ConvertUniversal(item.sourcePath.c_str(), destDrive, OUT_MODE_ISO, cfg.gamesDir.c_str(), cfg.xgamesDir.c_str(), relTmp.c_str(), baseNm.c_str(), LogPrintf) == 0) {
                std::string rippedSrc = FindExtractedSourceInDir(tmpDir);
                const char *rnm = strrchr(rippedSrc.c_str(), '\\');
                std::string zipName = SanitizeFatxZipBaseName(StripArchiveOrIsoExt(rnm ? (rnm + 1) : baseNm));
                std::string zipOutDir = GetRoutedZipOutDir(drv, cfg, rippedSrc);
                LogPrintf("Output ZIP folder: %s\n", zipOutDir.c_str());
                return CreateMultipartZipFromPath(rippedSrc.c_str(), zipOutDir.c_str(), zipName.c_str(), LogPrintf) ? 0 : 1;
            }
            return 1;
        } else if (IsSupportedArchiveFile(item.sourcePath.c_str())) {
            bool hasPrev = keepTempOnReuse && (GetFileAttributesA((tmpDir + "\\.omni_extracted_ok").c_str()) != INVALID_FILE_ATTRIBUTES);
            if (!hasPrev) {
                DeletePathRecursive(tmpDir.c_str());
                LogPrintf("Extracting archive before repacking as Multi-Part ZIP...\n");
                if (!ExtractArchiveToDir(item.sourcePath.c_str(), tmpDir.c_str(), LogPrintf)) return 1;
                FILE *mf = fopen((tmpDir + "\\.omni_extracted_ok").c_str(), "w"); if (mf) fclose(mf);
            } else {
                LogPrintf("Reusing verified extracted temp in %s...\n", tmpDir.c_str());
            }
            std::string innerSrc = FindExtractedSourceInDir(tmpDir);
            std::string zipOutDir = GetRoutedZipOutDir(drv, cfg, innerSrc);
            LogPrintf("Output ZIP folder: %s\n", zipOutDir.c_str());
            return CreateMultipartZipFromPath(tmpDir.c_str(), zipOutDir.c_str(), baseNm.c_str(), LogPrintf) ? 0 : 1;
        } else {
            std::string zipOutDir = GetRoutedZipOutDir(drv, cfg, item.sourcePath);
            LogPrintf("Output ZIP folder: %s\n", zipOutDir.c_str());
            return CreateMultipartZipFromPath(item.sourcePath.c_str(), zipOutDir.c_str(), baseNm.c_str(), LogPrintf) ? 0 : 1;
        }
    } else if (IsSupportedArchiveFile(item.sourcePath.c_str())) {
        std::string baseNm = StripArchiveOrIsoExt(item.displayName);
        bool hasPrev = keepTempOnReuse && (GetFileAttributesA((tmpDir + "\\.omni_extracted_ok").c_str()) != INVALID_FILE_ATTRIBUTES);

        // Try direct single-pass streaming ZIP -> GOD / Folder first (skips 7.3 GiB temp ISO)
        if (!hasPrev && IsZipArchivePath(item.sourcePath) && (mode == OUT_MODE_GOD || mode == OUT_MODE_FOLDER)) {
            LogPrintf("Attempting direct %s streaming (no temp ISO)...\n", (mode == OUT_MODE_GOD) ? "ZIP->GOD" : "ZIP->Folder");
            int zRc = (mode == OUT_MODE_GOD)
                ? ConvertZipToGodDirect(item.sourcePath.c_str(), destDrive, baseNm.c_str(), LogPrintf)
                : ConvertZipToFolderDirect(item.sourcePath.c_str(), destDrive, cfg.gamesDir.c_str(), cfg.xgamesDir.c_str(), baseNm.c_str(), LogPrintf);
            if (zRc == 0) return 0;
            LogPrintf("Direct streaming did not complete (rc=%d); falling back to standard archive extraction...\n", zRc);
        }

        if (!hasPrev) {
            DeletePathRecursive(tmpDir.c_str());
            LogPrintf("Extracting archive to temp folder (%s)...\n", tmpDir.c_str());
            if (!ExtractArchiveToDir(item.sourcePath.c_str(), tmpDir.c_str(), LogPrintf)) return 1;
            FILE *mf = fopen((tmpDir + "\\.omni_extracted_ok").c_str(), "w"); if (mf) fclose(mf);
        } else {
            LogPrintf("Reusing verified extracted temp in %s...\n", tmpDir.c_str());
        }

        std::string innerSrc = FindExtractedSourceInDir(tmpDir);
        LogPrintf("Archive ready -> converting %s...\n", innerSrc.c_str());
        int rc = ConvertUniversal(innerSrc.c_str(), destDrive, mode, cfg.gamesDir.c_str(), cfg.xgamesDir.c_str(), cfg.isosDir.c_str(), baseNm.c_str(), LogPrintf);
        if (rc != 0 && mode == 1) {
            std::string fallbackDir = drv + cfg.gamesDir + "\\" + SanitizeFatxZipBaseName(baseNm);
            LogPrintf("Non-executable archive -> extracting directly to %s...\n", fallbackDir.c_str());
            rc = ExtractArchiveToDir(item.sourcePath.c_str(), fallbackDir.c_str(), LogPrintf) ? 0 : 1;
        }
        return rc;
    } else {
        return ConvertUniversal(item.sourcePath.c_str(), destDrive, mode, cfg.gamesDir.c_str(), cfg.xgamesDir.c_str(), cfg.isosDir.c_str(), item.displayName.c_str(), LogPrintf);
    }
}

static void ExecuteConversionBatch(const std::vector<QueueItem> &queueIn, std::vector<bool> &completed, const char *destDrive, int outMode, const AppFolders &cfg) {
    std::vector<QueueItem> queue = queueIn;
    for (size_t i = 0; i < queue.size(); ++i) {
        if (queue[i].itemId.empty()) {
            char idBuf[16]; _snprintf(idBuf, sizeof(idBuf), "n%u", (unsigned int)(i + 1));
            queue[i].itemId = idBuf;
        }
    }
    WriteQueueStateFile(queue, completed, destDrive, outMode);
    std::string drv = destDrive;
    if (!drv.empty() && drv[drv.size() - 1] != '\\') drv += "\\";
    ForceCreateDirectoryTree((drv + "omni_tmp").c_str());

    std::vector<QueueItem> retryItems;
    std::string rDrv; int rMode = outMode;
    LoadOmniRetryQueue(retryItems, rDrv, rMode);

    SaverStartQueueMonitor(g_con);

    for (size_t q = 0; q < queue.size(); ++q) {
        if (completed[q]) continue;
        EnforceOmniSpaceGuard(drv, retryItems, destDrive, outMode);
        int mode = (queue[q].itemMode >= 0) ? queue[q].itemMode : outMode;
        ClearScreen();
        ULARGE_INTEGER freeAvail = {0}, totalBytes = {0}, totalFree = {0};
        if (mode != 4 && GetDiskFreeSpaceExA(drv.c_str(), &freeAvail, &totalBytes, &totalFree)) {
            double freeGb = (double)freeAvail.QuadPart / (1024.0 * 1024.0 * 1024.0);
            LogPrintf("[%s | %u/%u] Processing %s (Dest Free: %.2f GB)...\n\n", queue[q].itemId.c_str(), (unsigned int)(q + 1), (unsigned int)queue.size(), queue[q].displayName.c_str(), freeGb);
            if (freeAvail.QuadPart < 512ULL * 1024ULL * 1024ULL) {
                LogPrintf("\x8D" "WARNING: Very low free space on %s (%.2f GB)!\x9D" "\n\n", drv.c_str(), freeGb);
            }
        } else {
            LogPrintf("[%s | %u/%u] Processing %s...\n\n", queue[q].itemId.c_str(), (unsigned int)(q + 1), (unsigned int)queue.size(), queue[q].displayName.c_str());
        }

        int rc = RunOmniSingleItem(queue[q], drv, destDrive, mode, cfg, false);

        if (rc == 0 || rc == 2) {
            DeletePathRecursive(GetOmniItemTempDir(drv, queue[q].itemId).c_str());
            if (rc == 0 && mode != 4 && queue[q].deleteAfter) DeletePathRecursive(queue[q].sourcePath.c_str());
            completed[q] = true;
            WriteQueueStateFile(queue, completed, destDrive, outMode);
        } else {
            LogPrintf("\n\x8D" "[QUEUE ERROR] [%s] failed (%s) - preserving temp & moving to Retry Queue...\x9D" "\n",
                      queue[q].itemId.c_str(), queue[q].displayName.c_str());
            QueueItem rItem = queue[q];
            rItem.retryStage = 1;
            retryItems.push_back(rItem);
            SaveOmniRetryQueue(retryItems, destDrive, outMode);
            completed[q] = true;
            WriteQueueStateFile(queue, completed, destDrive, outMode);
            EnforceOmniSpaceGuard(drv, retryItems, destDrive, outMode);
        }
    }
    DeleteFileA(QUEUE_STATE_FILE);

    // Process persistent 2-stage Retry Queue after primary batch completes
    std::vector<std::string> permanentFails;
    while (!retryItems.empty()) {
        EnforceOmniSpaceGuard(drv, retryItems, destDrive, outMode);
        QueueItem item = retryItems[0];
        if (item.retryStage < 1) item.retryStage = 1;
        int mode = (item.itemMode >= 0) ? item.itemMode : outMode;
        ClearScreen();
        LogPrintf("[RETRY %d/2 - %s] [%s] Processing %s (%u left in retry queue)...\n\n",
                  item.retryStage == 1 ? 1 : 2,
                  item.retryStage == 1 ? "RESUME TEMP" : "FRESH",
                  item.itemId.c_str(), item.displayName.c_str(), (unsigned int)retryItems.size());

        int rc = RunOmniSingleItem(item, drv, destDrive, mode, cfg, item.retryStage == 1);
        if (rc == 0 || rc == 2) {
            DeletePathRecursive(GetOmniItemTempDir(drv, item.itemId).c_str());
            if (rc == 0 && mode != 4 && item.deleteAfter) DeletePathRecursive(item.sourcePath.c_str());
            retryItems.erase(retryItems.begin());
            SaveOmniRetryQueue(retryItems, destDrive, outMode);
        } else if (item.retryStage == 1) {
            LogPrintf("\n[RETRY 1/2 FAILED] [%s] Clearing temp & moving to back of retry queue for final fresh attempt...\n", item.itemId.c_str());
            DeletePathRecursive(GetOmniItemTempDir(drv, item.itemId).c_str());
            item.retryStage = 2;
            retryItems.erase(retryItems.begin());
            retryItems.push_back(item);
            SaveOmniRetryQueue(retryItems, destDrive, outMode);
        } else {
            LogPrintf("\n\x8D" "[PERMANENT FAILURE] [%s] %s - logged to %s\x9D" "\n", item.itemId.c_str(), item.displayName.c_str(), OMNI_FAILED_LOG_FILE);
            DeletePathRecursive(GetOmniItemTempDir(drv, item.itemId).c_str());
            LogOmniPermanentFailure(item, "Failed initial pass, retry 1/2 (temp), and retry 2/2 (fresh)");
            permanentFails.push_back(std::string("[") + item.itemId + "] " + item.displayName);
            retryItems.erase(retryItems.begin());
            SaveOmniRetryQueue(retryItems, destDrive, outMode);
        }
    }

    SaverStopQueueMonitor(g_con);

    if (!permanentFails.empty()) {
        LogPrintf("\n\x8D" "=== Batch Finished With %u Permanent Failure(s) ===\x9D" "\n", (unsigned int)permanentFails.size());
        for (size_t i = 0; i < permanentFails.size(); ++i) LogPrintf("  [FAIL] %s\n", permanentFails[i].c_str());
        LogPrintf("  Logged to %s. Press A to continue...\n", OMNI_FAILED_LOG_FILE);
        WaitButtonRelease(); XINPUT_STATE st;
        while (!(XInputGetState(0, &st) == ERROR_SUCCESS && (st.Gamepad.wButtons & XINPUT_GAMEPAD_A))) Sleep(50);
        WaitButtonRelease();
    }
}
#endif




