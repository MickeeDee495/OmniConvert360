scriptTitle       = "OmniConvert360 Launcher"
scriptAuthor      = "MickeeDee495"
scriptVersion     = 3
scriptDescription = "Browse Aurora library titles or drives/folders, pick output format (GOD / Folder / XISO / Multi-Part ZIP) & destination, and queue a one-shot OmniConvert360 job."
scriptIcon        = "icon.png"
scriptPermissions = { "filesystem", "content", "sql", "settings" }

-- ============================================================================
-- OmniConvert360 Aurora Utility Script (by MickeeDee495)
-- Install to: Aurora\User\Scripts\Utility\OmniConvert360\Main.lua
-- ============================================================================

local function TrimSlash(p)
    if not p then return "" end
    p = tostring(p):gsub("/", "\\")
    while #p > 3 and p:sub(-1) == "\\" do
        p = p:sub(1, -2)
    end
    return p
end

local function EnsureTrailSlash(p)
    p = tostring(p or ""):gsub("/", "\\")
    if p ~= "" and p:sub(-1) ~= "\\" then p = p .. "\\" end
    return p
end

-- Normalize Aurora drive aliases (e.g. "Hdd:\" -> "Hdd1:\") for OmniConvert360
local function NormalizeForOmni(p)
    p = tostring(p or ""):gsub("/", "\\")
    p = p:gsub("^([Hh][Dd][Dd]):\\", "Hdd1:\\")
    p = p:gsub("^([Hh][Dd][Dd]):$", "Hdd1:\\")
    return p
end

local function FileExists(path)
    if FileSystem and FileSystem.FileExists then
        local ok, res = pcall(FileSystem.FileExists, path)
        if ok and res then return true end
    end
    local f = io.open(path, "rb")
    if f then f:close(); return true end
    return false
end

local function DirExists(path)
    if FileSystem and FileSystem.DirectoryExists then
        local ok, res = pcall(FileSystem.DirectoryExists, path)
        if ok and res then return true end
    end
    if FileSystem and FileSystem.GetFilesAndDirectories then
        local ok, res = pcall(FileSystem.GetFilesAndDirectories, EnsureTrailSlash(path))
        if ok and type(res) == "table" then return true end
    end
    return false
end

-- Robust directory listing supporting all Aurora 0.6/0.7b FileSystem return shapes
local function ListDirRobust(dirPath)
    local dirs, files = {}, {}
    local seen = {}
    local base = EnsureTrailSlash(dirPath)

    local function AddEntry(name, isDir)
        if not name or name == "" or name == "." or name == ".." then return end
        local key = name:lower()
        if seen[key] then return end
        seen[key] = true
        if isDir then
            table.insert(dirs, name)
        else
            table.insert(files, name)
        end
    end

    if FileSystem and FileSystem.GetFilesAndDirectories then
        local ok, items = pcall(FileSystem.GetFilesAndDirectories, base)
        if ok and type(items) == "table" then
            for _, item in pairs(items) do
                if type(item) == "table" then
                    local nm = item.Name or item.name or item.FileName or item.filename
                    local attr = tonumber(item.Attributes or item.attributes or 0) or 0
                    local isD = (item.IsDirectory == true) or (math.floor((attr % 32) / 16) == 1)
                    if not isD and nm and DirExists(base .. nm) then isD = true end
                    AddEntry(nm, isD)
                elseif type(item) == "string" then
                    AddEntry(item, DirExists(base .. item))
                end
            end
        end
    end

    if #dirs == 0 and #files == 0 and FileSystem then
        if FileSystem.GetDirectories then
            local ok, dlist = pcall(FileSystem.GetDirectories, base)
            if ok and type(dlist) == "table" then
                for _, d in pairs(dlist) do
                    local nm = (type(d) == "table") and (d.Name or d.name) or tostring(d)
                    AddEntry(nm, true)
                end
            end
        end
        if FileSystem.GetFiles then
            local ok, flist = pcall(FileSystem.GetFiles, base)
            if ok and type(flist) == "table" then
                for _, f in pairs(flist) do
                    local nm = (type(f) == "table") and (f.Name or f.name) or tostring(f)
                    AddEntry(nm, false)
                end
            end
        end
    end

    table.sort(dirs, function(a, b) return a:lower() < b:lower() end)
    table.sort(files, function(a, b) return a:lower() < b:lower() end)
    return dirs, files
end

local function EndsWithAny(str, exts)
    local low = str:lower()
    for _, e in ipairs(exts) do
        if #low > #e and low:sub(-#e) == e then return true end
    end
    return false
end

-- Auto-locate OmniConvert360 install directory (via Aurora SQL DB or common paths)
local function FindOmniInstall()
    local candidates = {
        "Hdd1:\\Apps\\OmniConvert360",
        "Hdd1:\\Homebrew\\OmniConvert360",
        "Hdd1:\\OmniConvert360",
        "Usb0:\\Apps\\OmniConvert360",
        "Usb0:\\Homebrew\\OmniConvert360",
        "Usb1:\\Apps\\OmniConvert360"
    }
    if Sql and Sql.ExecuteFetchRows then
        local ok, rows = pcall(Sql.ExecuteFetchRows,
            "SELECT c.Directory, c.Executable, m.MountPoint " ..
            "FROM ContentItems c " ..
            "LEFT JOIN ScanPaths s ON c.ScanPathId = s.Id " ..
            "LEFT JOIN MountedDevices m ON s.DeviceId = m.DeviceId " ..
            "WHERE c.TitleName LIKE '%OmniConvert%' OR c.Executable LIKE '%OmniConvert%' OR c.Directory LIKE '%OmniConvert%'"
        )
        if ok and type(rows) == "table" then
            for _, r in pairs(rows) do
                if r.MountPoint and r.Directory then
                    local mp = TrimSlash(r.MountPoint)
                    local dir = tostring(r.Directory):gsub("^\\+", "")
                    table.insert(candidates, 1, TrimSlash(mp .. "\\" .. dir))
                end
            end
        end
    end
    for _, dir in ipairs(candidates) do
        if FileExists(dir .. "\\default.xex") then return dir, dir .. "\\default.xex" end
        if FileExists(dir .. "\\OmniConvert360.xex") then return dir, dir .. "\\OmniConvert360.xex" end
    end
    return "Hdd1:\\Apps\\OmniConvert360", "Hdd1:\\Apps\\OmniConvert360\\default.xex"
end

-- Query Aurora's SQL database for human-readable game titles (GOD & Folder games)
local function BuildAuroraLibraryList()
    local entries = {}
    if Sql and Sql.ExecuteFetchRows then
        local ok, rows = pcall(Sql.ExecuteFetchRows,
            "SELECT c.TitleName, c.Directory, c.Executable, c.FileType, m.MountPoint " ..
            "FROM ContentItems c " ..
            "LEFT JOIN ScanPaths s ON c.ScanPathId = s.Id " ..
            "LEFT JOIN MountedDevices m ON s.DeviceId = m.DeviceId " ..
            "WHERE c.TitleName IS NOT NULL AND c.TitleName != '' " ..
            "ORDER BY c.TitleName COLLATE NOCASE ASC"
        )
        if ok and type(rows) == "table" then
            for _, r in pairs(rows) do
                local mp = r.MountPoint and TrimSlash(r.MountPoint) or ""
                local dir = tostring(r.Directory or ""):gsub("^\\+", "")
                local exe = tostring(r.Executable or "")
                if mp ~= "" and dir ~= "" then
                    local fullDir = TrimSlash(mp .. "\\" .. dir)
                    local fullPath = fullDir
                    local tag = "[Folder]"
                    local lowDir = fullDir:lower()
                    if lowDir:find("\\00007000") or lowDir:find("\\00005000") or tonumber(r.FileType) == 1 then
                        tag = lowDir:find("\\00005000") and "[OG GOD]" or "[360 GOD]"
                        if exe ~= "" then fullPath = fullDir .. "\\" .. exe end
                    elseif exe:lower() == "default.xbe" then
                        tag = "[OG Folder]"
                    elseif exe:lower() == "default.xex" then
                        tag = "[360 Folder]"
                    end
                    table.insert(entries, {
                        label = tag .. " " .. tostring(r.TitleName),
                        path  = NormalizeForOmni(fullPath)
                    })
                end
            end
        end
    end

    -- Fallback: scan common GAMES / XGAMES folders if SQL returned nothing
    if #entries == 0 then
        local roots = {
            { "Hdd1:\\GAMES",  "[360 Folder]" },
            { "Hdd1:\\XGAMES", "[OG Folder]"  },
            { "Usb0:\\GAMES",  "[360 Folder]" },
            { "Usb0:\\XGAMES", "[OG Folder]"  }
        }
        for _, rt in ipairs(roots) do
            local dirs = ListDirRobust(rt[1])
            for _, d in ipairs(dirs) do
                table.insert(entries, {
                    label = rt[2] .. " " .. d,
                    path  = rt[1] .. "\\" .. d
                })
            end
        end
        table.sort(entries, function(a, b) return a.label:lower() < b.label:lower() end)
    end
    return entries
end

-- Interactive Drive / Folder / File browser (supports selecting ANY folder or file)
local function BrowseForSource()
    local driveList = {}
    local probeDrives = { "Hdd1:\\", "Usb0:\\", "Usb1:\\", "Hdd:\\" }
    local seenDrv = {}
    if Sql and Sql.ExecuteFetchRows then
        local ok, rows = pcall(Sql.ExecuteFetchRows, "SELECT MountPoint FROM MountedDevices")
        if ok and type(rows) == "table" then
            for _, r in pairs(rows) do
                if r.MountPoint then
                    local mp = EnsureTrailSlash(r.MountPoint)
                    local low = mp:lower()
                    if not seenDrv[low] and (low:find("hdd") or low:find("usb")) then
                        seenDrv[low] = true
                        table.insert(driveList, mp)
                    end
                end
            end
        end
    end
    for _, pd in ipairs(probeDrives) do
        local low = pd:lower()
        if not seenDrv[low] and DirExists(pd) then
            seenDrv[low] = true
            table.insert(driveList, pd)
        end
    end
    if #driveList == 0 then
        driveList = { "Hdd1:\\", "Usb0:\\", "Usb1:\\" }
    end

    local dPick = Script.ShowPopupList("Select Source Drive", "No drives detected.", driveList)
    if not dPick or dPick.Canceled then return nil end

    local stack = { driveList[dPick.Selected.Key] }
    local isoExts = { ".iso", ".xiso", ".iso.001", ".iso.000", ".iso.00" }
    local arcExts = { ".zip", ".zip.001", ".z01", ".7z", ".7z.001", ".rar", ".rar.001", ".r00" }

    while #stack > 0 do
        local cur = stack[#stack]
        local dirs, files = ListDirRobust(cur)
        local menuLabels, menuActions = {}, {}

        table.insert(menuLabels, "[SELECT THIS FOLDER] " .. TrimSlash(cur))
        table.insert(menuActions, { kind = "select", path = TrimSlash(cur) })

        table.insert(menuLabels, "[.. Up One Level]")
        table.insert(menuActions, { kind = "up" })

        for _, d in ipairs(dirs) do
            table.insert(menuLabels, "[DIR] " .. d)
            table.insert(menuActions, { kind = "dir", path = EnsureTrailSlash(cur) .. d })
        end
        for _, f in ipairs(files) do
            local tag = nil
            if EndsWithAny(f, isoExts) then tag = "[ISO] "
            elseif EndsWithAny(f, arcExts) or f:lower():match("%.part0*1%.rar$") then tag = "[ARC] "
            elseif not f:find("%.") then tag = "[FILE] " end
            if tag then
                table.insert(menuLabels, tag .. f)
                table.insert(menuActions, { kind = "select", path = EnsureTrailSlash(cur) .. f })
            end
        end

        local pick = Script.ShowPopupList("Browse: " .. TrimSlash(cur), "Folder is empty.", menuLabels)
        if not pick or pick.Canceled then return nil end
        local act = menuActions[pick.Selected.Key]
        if act.kind == "select" then
            return NormalizeForOmni(act.path)
        elseif act.kind == "up" then
            table.remove(stack)
        elseif act.kind == "dir" then
            table.insert(stack, act.path)
        end
    end
    return nil
end

local function InstallOmniAuroraArtwork()
    local baseDir = ""
    if Script and Script.GetBasePath then
        local ok, bp = pcall(Script.GetBasePath)
        if ok and bp then baseDir = EnsureTrailSlash(bp) end
    end
    local coverPath = baseDir .. "cover.png"
    local iconPath  = baseDir .. "icon.png"
    if not FileExists(coverPath) then coverPath = iconPath end
    if not FileExists(coverPath) then
        Script.ShowMessageBox("Artwork Missing", "Could not find cover.png or icon.png in:\n" .. baseDir, "OK")
        return
    end

    local contentId = nil
    if Sql and Sql.ExecuteFetchRows then
        local ok, rows = pcall(Sql.ExecuteFetchRows,
            "SELECT Id FROM ContentItems WHERE TitleId = 1330446337 OR TitleName LIKE '%OmniConvert%' OR Directory LIKE '%OmniConvert%' LIMIT 1"
        )
        if ok and type(rows) == "table" then
            for _, r in pairs(rows) do
                if r.Id then contentId = tonumber(r.Id); break end
            end
        end
    end

    if not contentId and Content and Content.FindContent then
        local ok, found = pcall(Content.FindContent, 0x4F4D0001, "OmniConvert")
        if ok and type(found) == "table" then
            for _, item in pairs(found) do
                if type(item) == "table" and (item.Id or item.ContentId) then
                    contentId = tonumber(item.Id or item.ContentId)
                    break
                end
            end
        end
    end

    if not contentId then
        Script.ShowMessageBox(
            "OmniConvert360 Not Found in Aurora DB",
            "Make sure Aurora has scanned your OmniConvert360 folder first, then run this option again.",
            "OK"
        )
        return
    end

    if Content then
        if Content.SetTitle then pcall(Content.SetTitle, contentId, "OmniConvert360") end
        if Content.SetDeveloper then pcall(Content.SetDeveloper, contentId, "MickeeDee495") end
        if Content.SetPublisher then pcall(Content.SetPublisher, contentId, "MickeeDee495") end
        if Content.SetDescription then pcall(Content.SetDescription, contentId, "On-console Xbox 360 & Original Xbox master converter, archive tool, and GOD patcher.") end
    end

    local boxType  = (AssetType and (AssetType.Boxart or AssetType.Cover)) or 0
    local iconType = (AssetType and AssetType.Icon) or 3
    local coverOk, iconOk = false, false

    if Content and Content.SetAsset then
        local ok1, r1 = pcall(Content.SetAsset, contentId, coverPath, boxType)
        if ok1 and r1 then coverOk = true end
        if not coverOk then
            local ok2, r2 = pcall(Content.SetAsset, coverPath, boxType)
            if ok2 and r2 then coverOk = true end
        end
        if FileExists(iconPath) then
            local ok3, r3 = pcall(Content.SetAsset, contentId, iconPath, iconType)
            if ok3 and r3 then iconOk = true end
            if not iconOk then
                local ok4, r4 = pcall(Content.SetAsset, iconPath, iconType)
                if ok4 and r4 then iconOk = true end
            end
        end
    end

    Script.ShowMessageBox(
        "OmniConvert360 Artwork Updated",
        "Metadata synced (Title / Author: MickeeDee495).\n" ..
        "Box Cover applied: " .. (coverOk and "Yes" or "Use Y -> Refresh") .. "\n" ..
        "Icon applied: " .. (iconOk and "Yes" or "Embedded in XEX") .. "\n\n" ..
        "Tip: Press Y -> Refresh on OmniConvert360 (or restart Aurora) to see changes immediately.",
        "OK"
    )
end

function main()
    local omniDir, omniXex = FindOmniInstall()

    -- 1. Pick Source Method (Aurora Human-Readable Library, Folder/File Browser, Optical Disc, or Artwork Installer)
    local srcMenu = Script.ShowPopupList(
        "OmniConvert360 v3.0 - Select Action",
        "Choose an option:",
        {
            "Aurora Library (Human-Readable Titles)",
            "Browse Drives / Folders / ISOs / Archives",
            "Optical Disc (Cdrom0:\\)",
            "Set OmniConvert360 Cover & Icon in Aurora"
        }
    )
    if not srcMenu or srcMenu.Canceled then return end

    if srcMenu.Selected.Key == 4 then
        InstallOmniAuroraArtwork()
        return
    end

    local srcPath = nil
    if srcMenu.Selected.Key == 1 then
        local lib = BuildAuroraLibraryList()
        if #lib == 0 then
            Script.ShowMessageBox("No Titles Found", "No scanned games found in Aurora library. Switching to Folder Browser.", "OK")
            srcPath = BrowseForSource()
        else
            local labels = {}
            for _, e in ipairs(lib) do table.insert(labels, e.label) end
            local pick = Script.ShowPopupList("Select Game (Aurora Library)", "No titles found.", labels)
            if not pick or pick.Canceled then return end
            srcPath = lib[pick.Selected.Key].path
        end
    elseif srcMenu.Selected.Key == 2 then
        srcPath = BrowseForSource()
    else
        srcPath = "Cdrom0:\\"
    end

    if not srcPath or srcPath == "" then return end

    -- 2. Output Format Selection Dialog
    local modes = {
        "GOD (00007000 / 00005000)",
        "Extracted Folder (GAMES / XGAMES + Cleanup)",
        "XISO (ISOS\\360 or ISOS\\OG, auto-split)",
        "Multi-Part ZIP (ZIPS\\360|OG|DLC or SAVES\\360|OG)"
    }
    local modePick = Script.ShowPopupList("Select Output Format", "Choose output format:", modes)
    if not modePick or modePick.Canceled then return end
    local outMode = modePick.Selected.Key - 1 -- 0=GOD, 1=Folder, 2=XISO, 3=ZIP

    -- 3. Destination Drive Dialog
    local destDrives = { "Hdd1:\\", "Usb0:\\", "Usb1:\\" }
    local dstPick = Script.ShowPopupList("Select Destination Drive", "Choose destination drive:", destDrives)
    if not dstPick or dstPick.Canceled then return end
    local destDrive = destDrives[dstPick.Selected.Key]

    -- 4. Delete Original Prompt (skip for Optical Disc)
    local delFlag = 0
    if srcPath ~= "Cdrom0:\\" then
        local delMsg = Script.ShowMessageBox(
            "Delete Original After Converting?",
            "Source: " .. srcPath .. "\nOutput: " .. modes[outMode + 1] .. "\nDest: " .. destDrive,
            "No (Keep Original)",
            "Yes (Delete Original)"
        )
        if not delMsg or delMsg.Canceled then return end
        if delMsg.Button == 2 then delFlag = 1 end
    end

    -- 5. Write 4-line game:\target.txt next to OmniConvert360
    local targetFile = omniDir .. "\\target.txt"
    local f = io.open(targetFile, "w")
    if not f then
        Script.ShowMessageBox(
            "Error Writing target.txt",
            "Could not write:\n" .. targetFile .. "\n\nMake sure OmniConvert360 is installed at:\n" .. omniDir,
            "OK"
        )
        return
    end
    f:write(srcPath .. "\n" .. destDrive .. "\n" .. tostring(delFlag) .. "\n" .. tostring(outMode) .. "\n")
    f:close()

    -- 6. Attempt direct launch if exposed by Aurora, otherwise notify user cleanly
    local launched = false
    if Aurora and Aurora.LaunchXex then
        launched = pcall(Aurora.LaunchXex, omniXex)
    elseif Kernel and Kernel.LaunchXex then
        launched = pcall(Kernel.LaunchXex, omniXex)
    end
    if not launched then
        Script.ShowMessageBox(
            "OmniConvert360 Job Ready!",
            "Saved one-shot job to:\n" .. targetFile .. "\n\nLaunch OmniConvert360 now to run it automatically!",
            "OK"
        )
    end
end
