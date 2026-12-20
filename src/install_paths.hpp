#pragma once

#include <stdint.h>
#include <set>
#include <string>
#include <vector>

// Where the console puts an installed package, and the files BGFT leaves behind. The title id and the
// entitlement label come from the package's content id, "EP0001-CUSA03455_00-ENTITLEMENT0000A".
struct ContentIdParts
{
    bool ok = false;
    std::string titleId; // CUSA03455
    std::string label;   // the 16 characters after the last '-'
};
ContentIdParts ParseContentId(const std::string &contentId);

// CUSA12345 / PKGI13337: four capitals and five digits, never a system title (NPXS*).
bool SafeTitleId(const std::string &id);

// The shape of every content id the console writes, XXNNNN-TTTTTTTTT_NN-LLLLLLLLLLLLLLLL: capitals and digits (the "_NN" only
// digits) around the fixed '-' and '_', so an id can never name a path.
bool ValidContentId(const std::string &id);

// 1 to 16 capitals and digits: a title id from a catalog that ends up in a file name.
bool PlainTitleId(const std::string &id);

// The content id in the header of a .pkg (offset 0x40), "" when the file is unreadable, not a package or holds anything but a valid id.
std::string PkgContentId(const std::string &path);

// Where a package in the downloads folder `dir` is renamed to for the install: dir + its content id (else title id and size) + ".pkg".
// Always a plain file name inside `dir`, whatever the package or the catalog says.
std::string PlainPkgPath(const std::string &dir, const std::string &contentId, const std::string &titleId, int64_t size);

// What an install leaves on disk (kind is a ContentKind): /user/app/<id>/app.pkg for a game or app,
// /user/patch/<id>/patch.pkg for an update, /user/addcont/<id>/<label>/ac.pkg for a DLC; the same under
// /mnt/ext0 when the console installed to extended storage. Empty when it can't be known (themes,
// unknown content id): the install can't be checked.
std::vector<std::string> InstalledPkgPaths(int kind, const std::string &titleId, const std::string &contentId);

// Where installed DLCs live: /user/addcont/ and /mnt/ext0/user/addcont/ (under HOST_SMOKE: FPKGI_DIR "addcont/").
std::vector<std::string> AddcontRoots();
// The labels (of those asked) whose <root><titleId>/<label>/ac.pkg exists and isn't empty, in any root.
// One stat per label and root, and none when the title has no folder in a root (no readdir: the
// console's musl readdir isn't proven against the kernel's dirent layout).
std::set<std::string> InstalledDlcLabels(const std::string &titleId, const std::vector<std::string> &labels,
                                         const std::vector<std::string> &roots);

struct FileStamp
{
    int64_t size = -1; // -1: missing
    int64_t mtime = -1;
};
FileStamp StampOf(const std::string &path);
// The install put something new in place: the file exists, is not empty, and is not the very same file
// as before the install (new, or another size or time).
bool InstallApplied(const FileStamp &before, const FileStamp &after);

// After BGFT reports 100%: the installed package counts once it is new (InstallApplied), has at least
// minSize bytes and looks the same on two checks in a row (the console finished writing it). Poll Check
// every 2-3 s; the caller keeps its own upper time limit.
struct ApplyWatch
{
    int index = -1; // path seen applied at the last check
    FileStamp last;
    bool Check(const std::vector<std::string> &paths, const std::vector<FileStamp> &before, int64_t minSize,
               std::string *where, FileStamp *now);
};

struct CleanupResult
{
    std::vector<std::string> deleted; // paths
    int64_t bytes = 0;
};
// Deletes <root>/<titleId>/download0.dat and download0_info.dat (BGFT's working files, up to ~10 GB).
// Nothing happens for an id that isn't a plain title id.
CleanupResult CleanBgftLeftovers(const std::string &root, const std::string &titleId);

// Free space a local install needs on the console. Real data (God of War, 38.7 GB): with the pkg
// already in Downloads and ~79 GiB (84.8 GB) free, BGFT still refused with "not enough free space":
// the console copies the package and keeps a work area (download0) and a system reserve besides the
// pkg itself; 2 x pkg + 5 GB (82.4 GB) would have let it through.
// Before installing (the pkg is already on disk): free >= 2.25 x pkg + 5 GB.
// Before downloading: free >= 3.25 x pkg + 5 GB, less what a partial download already holds.
// Factors in quarters. Not met: the UI warns with "Try anyway"; the log line "Free space (...)" is
// there to calibrate them.
const uint64_t kSpaceInstallQuarters = 9;   // 2.25
const uint64_t kSpaceDownloadQuarters = 13; // 3.25
const uint64_t kSpaceReserve = 5ULL * 1000 * 1000 * 1000;
uint64_t SpaceNeededToInstall(uint64_t pkgSize);
uint64_t SpaceNeededToDownload(uint64_t pkgSize, uint64_t alreadyOnDisk);
