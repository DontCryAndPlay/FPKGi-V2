#include "install_paths.hpp"
#include "config.hpp"
#include "util.hpp"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

ContentIdParts ParseContentId(const std::string &contentId)
{
    ContentIdParts parts;
    // XXNNNN-TTTTTTTTT_00-LLLLLLLLLLLLLLLL
    if (contentId.size() != 36 || contentId[6] != '-' || contentId[16] != '_' || contentId[19] != '-')
        return parts;
    parts.titleId = contentId.substr(7, 9);
    parts.label = contentId.substr(20);
    parts.ok = SafeTitleId(parts.titleId);
    return parts;
}

bool SafeTitleId(const std::string &id)
{
    if (id.size() != 9)
        return false;
    for (size_t i = 0; i < 9; i++)
    {
        bool letter = id[i] >= 'A' && id[i] <= 'Z';
        bool digit = id[i] >= '0' && id[i] <= '9';
        if (i < 4 ? !letter : !digit)
            return false;
    }
    return id.compare(0, 4, "NPXS") != 0;
}

bool ValidContentId(const std::string &id)
{
    if (id.size() != 36)
        return false;
    for (size_t i = 0; i < id.size(); i++)
    {
        char c = id[i];
        bool digit = c >= '0' && c <= '9';
        bool alnum = digit || (c >= 'A' && c <= 'Z');
        if (i == 6 || i == 19)
        {
            if (c != '-')
                return false;
        }
        else if (i == 16)
        {
            if (c != '_')
                return false;
        }
        else if ((i == 17 || i == 18) ? !digit : !alnum)
            return false;
    }
    return true;
}

bool PlainTitleId(const std::string &id)
{
    if (id.empty() || id.size() > 16)
        return false;
    for (char c : id)
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
            return false;
    return true;
}

std::string PkgContentId(const std::string &path)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f)
        return "";
    char header[0x40 + 0x24 + 1] = {0};
    size_t n = fread(header, 1, 0x40 + 0x24, f);
    fclose(f);
    if (n < 0x40 + 0x24 || memcmp(header, "\x7F" "CNT", 4) != 0)
        return "";
    std::string id(header + 0x40, 0x24);
    return ValidContentId(id) ? id : "";
}

std::string PlainPkgPath(const std::string &dir, const std::string &contentId, const std::string &titleId, int64_t size)
{
    std::string name = contentId;
    if (!ValidContentId(name))
        name = (PlainTitleId(titleId) ? titleId : std::string("pkg")) + "-" + std::to_string((long long)size);
    return dir + name + ".pkg";
}

std::vector<std::string> InstalledPkgPaths(int kind, const std::string &titleId, const std::string &contentId)
{
    std::vector<std::string> paths;
    ContentIdParts parts = ParseContentId(contentId);
    std::string id = parts.ok ? parts.titleId : titleId;
    if (!SafeTitleId(id) || kind == KIND_THEMES)
        return paths;
    std::string tail;
    if (kind == KIND_UPDATES)
        tail = "/user/patch/" + id + "/patch.pkg";
    else if (kind == KIND_DLC)
    {
        if (!parts.ok || parts.label.empty())
            return paths;
        for (char c : parts.label)
            if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
                return paths;
        tail = "/user/addcont/" + id + "/" + parts.label + "/ac.pkg";
    }
    else
        tail = "/user/app/" + id + "/app.pkg";
    paths.push_back(tail);
    paths.push_back("/mnt/ext0" + tail);
    return paths;
}

std::vector<std::string> AddcontRoots()
{
#ifdef HOST_SMOKE
    return {FPKGI_DIR "addcont/"};
#else
    return {"/user/addcont/", "/mnt/ext0/user/addcont/"};
#endif
}

std::set<std::string> InstalledDlcLabels(const std::string &titleId, const std::vector<std::string> &labels,
                                         const std::vector<std::string> &roots)
{
    std::set<std::string> found;
    if (!SafeTitleId(titleId))
        return found;
    for (const std::string &root : roots)
    {
        std::string dir = root + (!root.empty() && root.back() == '/' ? "" : "/") + titleId + "/";
        if (!DirExists(dir))
            continue;
        for (const std::string &label : labels)
        {
            bool plain = label.size() == 16;
            for (char c : label)
                if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
                    plain = false;
            if (plain && !found.count(label) && FileSize(dir + label + "/ac.pkg") > 0)
                found.insert(label);
        }
    }
    return found;
}

FileStamp StampOf(const std::string &path)
{
    FileStamp stamp;
    stamp.size = FileSize(path);
    stamp.mtime = stamp.size >= 0 ? FileMTime(path) : -1;
    return stamp;
}

bool InstallApplied(const FileStamp &before, const FileStamp &after)
{
    if (after.size <= 0)
        return false;
    return before.size < 0 || after.size != before.size || after.mtime != before.mtime;
}

bool ApplyWatch::Check(const std::vector<std::string> &paths, const std::vector<FileStamp> &before, int64_t minSize,
                       std::string *where, FileStamp *now)
{
    for (size_t i = 0; i < paths.size() && i < before.size(); i++)
    {
        FileStamp stamp = StampOf(paths[i]);
        if (!InstallApplied(before[i], stamp) || (minSize > 0 && stamp.size < minSize))
            continue;
        bool stable = index == (int)i && stamp.size == last.size && stamp.mtime == last.mtime;
        index = (int)i;
        last = stamp;
        if (where)
            *where = paths[i];
        if (now)
            *now = stamp;
        return stable;
    }
    index = -1;
    return false;
}

CleanupResult CleanBgftLeftovers(const std::string &root, const std::string &titleId)
{
    CleanupResult result;
    if (!SafeTitleId(titleId) || root.empty())
        return result;
    static const char *const names[] = {"download0.dat", "download0_info.dat"};
    std::string dir = root + (root[root.size() - 1] == '/' ? "" : "/") + titleId + "/";
    for (const char *name : names)
    {
        std::string path = dir + name;
        int64_t size = FileSize(path);
        if (size < 0)
            continue;
        if (unlink(path.c_str()) == 0)
        {
            result.deleted.push_back(path);
            result.bytes += size;
        }
    }
    return result;
}

uint64_t SpaceNeededToInstall(uint64_t pkgSize)
{
    return pkgSize / 4 * kSpaceInstallQuarters + pkgSize % 4 * kSpaceInstallQuarters / 4 + kSpaceReserve;
}

uint64_t SpaceNeededToDownload(uint64_t pkgSize, uint64_t alreadyOnDisk)
{
    uint64_t need = pkgSize / 4 * kSpaceDownloadQuarters + pkgSize % 4 * kSpaceDownloadQuarters / 4 + kSpaceReserve;
    if (alreadyOnDisk > pkgSize)
        alreadyOnDisk = pkgSize;
    return need - alreadyOnDisk;
}
