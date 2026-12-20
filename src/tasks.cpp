#include "tasks.hpp"
#include "download.hpp"
#include "http.hpp"
#include "install_paths.hpp"
#include "installer.hpp"
#include "log.hpp"
#include "i18n.hpp"
#include "portal.hpp"
#include "selfupdate.hpp"
#include "system.hpp"
#include "util.hpp"

#include <atomic>
#include <deque>
#include <mutex>
#include <set>
#include <vector>
#include "threads.hpp"
#include <stdio.h>
#include <unistd.h>

static std::mutex s_mutex;
static std::deque<Item> s_queue;
static std::set<std::string> s_queuedUrls; // queued + running
static TaskStatus s_status;
static std::atomic<bool> s_cancelCurrent(false);
static std::atomic<bool> s_started(false);

static const int64_t kInstallStallMs = 15 * 60 * 1000;

static std::string PathFor(const Item &item, bool strict)
{
    std::string name = SanitizeFilename(PackageFileStem(item), strict);
    if (name.empty())
        name = std::string("content-") + KindLabel(item.kind);
    return g_config.downloadPath + "[" + item.titleId + "] " + name + ".pkg";
}

std::string TaskPackagePath(const Item &item)
{
    return PathFor(item, true);
}

static bool SizeMatches(const Item &item, int64_t size)
{
    return size > 0 && (item.size == 0 || (uint64_t)size == item.size);
}

bool TaskPackageDownloaded(const Item &item)
{
    return SizeMatches(item, FileSize(PathFor(item, true))) || SizeMatches(item, FileSize(PathFor(item, false)));
}

// A finished download from V2 (strict name) or from FPKGi 1.x (its looser name).
static std::string FindExisting(const Item &item)
{
    const bool modes[] = {true, false};
    for (bool strict : modes)
    {
        std::string path = PathFor(item, strict);
        if (SizeMatches(item, FileSize(path)) && IsValidPkgFile(path))
            return path;
    }
    return "";
}

uint64_t TaskSpaceNeeded(const Item &item)
{
    if (!g_config.directDownload || !FindExisting(item).empty())
        return SpaceNeededToInstall(item.size);
    int64_t partial = FileSize(TaskPackagePath(item) + ".resume");
    return SpaceNeededToDownload(item.size, partial > 0 ? (uint64_t)partial : 0);
}

// Messages are shown to the player: translated here (dynamic ones arrive already translated).
static void SetPhase(int phase, const std::string &messageIn)
{
    std::string message = T(messageIn.c_str());
    std::lock_guard<std::mutex> lock(s_mutex);
    s_status.phase = phase;
    s_status.message = message;
}

static void Finish(const Item &item, int phase, const std::string &messageIn)
{
    std::string message = T(messageIn.c_str());
    const char *tag = phase == PHASE_DONE ? "OK" : phase == PHASE_CANCELLED ? "Cancelled" : "Failed";
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_status.phase = phase;
        s_status.message = message;
        s_status.installPercent = -1;
        if (phase == PHASE_DONE)
            s_status.done++;
        else if (phase == PHASE_FAILED)
            s_status.failed++;
        else if (phase == PHASE_CANCELLED)
            s_status.cancelled++;

        s_status.history.insert(s_status.history.begin(), std::string(tag) + ": " + TaskTitle(item) + " - " + message);
        if (s_status.history.size() > 6)
            s_status.history.resize(6);
        s_queuedUrls.erase(item.url);
    }

    LogFmt(phase == PHASE_DONE ? LOG_INFO : phase == PHASE_CANCELLED ? LOG_WARN : LOG_ERROR, "Task %s: [%s] %s - %s",
           tag, item.titleId.c_str(), item.name.c_str(), message.c_str());
    if (phase == PHASE_FAILED)
        Notify("FPKGi V2: failed\n%s\n%s", TaskTitle(item).c_str(), message.c_str());
}

static void SetInstallPercent(int percent)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    s_status.installPercent = percent;
}

// BGFT reports 100% when the package is copied, but the console applies it after that, and that can
// still fail (an update that hit 100% left /user/patch/<id>/ empty). So after 100% the task is followed
// until it is gone, and only then does the installed package (target, see InstalledPkgPaths) have to be
// there, new compared with before the install. taskGone: BGFT no longer has the task, so its working
// files can go. Returns true when the install is confirmed.
static const int64_t kApplyWaitMs = 20 * 60 * 1000;

// Where the installed package should appear (internal and extended storage) and how those files looked before the install.
struct InstallTarget
{
    std::vector<std::string> paths;
    std::vector<FileStamp> before;
    bool Empty() const { return paths.empty(); }
    // The first path holding a new package.
    bool Applied(std::string *where, FileStamp *now) const
    {
        for (size_t i = 0; i < paths.size(); i++)
        {
            FileStamp stamp = StampOf(paths[i]);
            if (now && i == 0)
                *now = stamp;
            if (InstallApplied(before[i], stamp))
            {
                if (where)
                    *where = paths[i];
                if (now)
                    *now = stamp;
                return true;
            }
        }
        return false;
    }
};

// verified: the installed package was seen in place, complete and no longer changing (its BGFT task may
// stay listed in Notifications for good; the console keeps finished tasks there).
static const int64_t kApplyPollMs = 2500;

// Free space where downloads go (the console's /user), logged raw with what the next step needs.
static bool FreeSpace(uint64_t &free, const char *why, uint64_t needed)
{
    DiskInfo disk;
    if (!GetDiskInfo(g_config.downloadPath, disk) && !GetDiskInfo("/user", disk))
    {
        LogFmt(LOG_WARN, "Free space (%s): unknown (statfs failed)", why);
        return false;
    }
    free = disk.free;
    LogFmt(LOG_INFO, "Free space (%s): %s; needs %.2f GB", why, DiskInfoRaw(disk).c_str(), needed / 1e9);
    return true;
}

// The rule isn't met: false (go on, logged) when the player chose "Try anyway" when queueing.
static bool RefuseForSpace(const Item &item, uint64_t needed, uint64_t free)
{
    if (free >= needed)
        return false;
    if (item.ignoreSpace)
    {
        LogFmt(LOG_WARN, "Free space below the rule (%.2f GB < %.2f GB); going on (\"Try anyway\").", free / 1e9, needed / 1e9);
        return false;
    }
    return true;
}

static std::string NeedsSpaceMessage(uint64_t needed, uint64_t free)
{
    return TF("Needs {0} free, {1} available", {FormatBytes(needed), FormatBytes(free)});
}

static bool WaitForBgft(int taskId, const InstallTarget &target, int64_t pkgSize, std::string &message, bool *taskGone,
                        bool *verified)
{
    ApplyWatch watch;
    int64_t lastWatch = 0;
    if (verified)
        *verified = false;
    int64_t lastChange = NowMs();
    int64_t reached100 = 0; // NowMs() when everything was transferred
    uint64_t lastTransferred = 0;
    int lastPercent = -1;
    int lastError = 0;
    int64_t errorSince = 0;
    int errors = 0;
    *taskGone = false;

    while (true)
    {
        if (s_cancelCurrent.load())
        {
            message = "Stopped following; the install continues in Notifications";
            return false;
        }

        InstallProgress p = InstallGetProgress(taskId);
        if (p.ret != 0)
        {
            // The task disappears from BGFT once it is complete.
            if (reached100 || lastPercent >= 99)
            {
                LogFmt(LOG_INFO, "BGFT task %d is gone (progress call 0x%08X), %d%% seen, last error_result 0x%08X", taskId,
                       (unsigned)p.ret, lastPercent, (unsigned)lastError);
                *taskGone = true;
                break;
            }
            if (++errors >= 20)
            {
                char code[16];
                snprintf(code, sizeof(code), "0x%08X", (unsigned)p.ret);
                message = TF("Install progress unavailable ({0})", {code});
                LogFmt(LOG_ERROR, "sceBgftServiceDownloadGetProgress(%d): 0x%08X", taskId, (unsigned)p.ret);
                return false;
            }
        }
        else
        {
            errors = 0;
            if (p.error != lastError)
                LogFmt(LOG_INFO, "BGFT task %d error_result 0x%08X (%llu of %llu bytes)", taskId, (unsigned)p.error,
                       (unsigned long long)p.transferred, (unsigned long long)p.length);
            lastError = p.error;
            // An error before anything was copied (the console refusing for lack of space, shown in
            // Notifications) left the task at "Installing..." for good: it counts too, once it has
            // stayed for 5 s.
            if (p.error == 0)
                errorSince = 0;
            else if (!errorSince)
                errorSince = NowMs();
            if (p.error != 0 && (p.transferred > 0 || NowMs() - errorSince >= 5000))
            {
                char code[16];
                snprintf(code, sizeof(code), "0x%08X", (unsigned)p.error);
                LogFmt(LOG_ERROR, "BGFT task %d error_result 0x%08X (%llu of %llu bytes%s)", taskId, (unsigned)p.error,
                       (unsigned long long)p.transferred, (unsigned long long)p.length, reached100 ? ", after 100%" : "");
                uint64_t free = 0, needed = SpaceNeededToInstall(pkgSize > 0 ? (uint64_t)pkgSize : 0);
                if (FreeSpace(free, "bgft-error", needed) && free < needed)
                    message = TF("Not enough free space to install: free {0}", {FormatBytes(free)}) + " (" + code + ")";
                else
                    message = TF("Install failed ({0})", {code});
                return false;
            }
            if (p.length > 0)
            {
                int percent = (int)(p.transferred * 100 / p.length);
                if (percent > 100)
                    percent = 100;
                if (percent != lastPercent)
                    SetInstallPercent(percent);
                lastPercent = percent;
                if (p.transferred >= p.length && !reached100)
                {
                    reached100 = NowMs();
                    LogFmt(LOG_INFO, "BGFT task %d: all %llu bytes transferred; waiting for the console to apply the package", taskId,
                           (unsigned long long)p.length);
                }
            }
            if (p.transferred != lastTransferred)
            {
                lastTransferred = p.transferred;
                lastChange = NowMs();
            }
        }

        if (reached100)
        {
            int64_t waited = NowMs() - reached100;
            // The task may stay listed: a complete package in place that stopped changing counts at once.
            if (!target.Empty() && pkgSize > 0 && NowMs() - lastWatch >= kApplyPollMs)
            {
                lastWatch = NowMs();
                std::string where;
                FileStamp now;
                if (watch.Check(target.paths, target.before, pkgSize, &where, &now))
                {
                    LogFmt(LOG_INFO, "BGFT task %d: %s is in place and stable (%lld bytes) %lld ms after 100%%.", taskId,
                           where.c_str(), (long long)now.size, (long long)waited);
                    message = "Installed";
                    if (verified)
                        *verified = true;
                    return true;
                }
            }
            if (target.Empty() && waited > 60000)
            {
                LogFmt(LOG_INFO, "BGFT task %d still listed after 100%%; nothing to check on disk for this package.", taskId);
                message = "Installed";
                return true;
            }
            if (waited > kApplyWaitMs)
            {
                LogFmt(LOG_WARN, "BGFT task %d still listed %lld s after 100%%; checking the result on disk.", taskId,
                       (long long)(waited / 1000));
                break;
            }
        }
        else if (NowMs() - lastChange > kInstallStallMs)
        {
            message = "No install progress for 15 min; check Notifications";
            return false;
        }
        SleepMs(500);
    }

    if (target.Empty())
    {
        LogFmt(LOG_WARN, "BGFT task %d finished; this kind of package can't be checked on disk.", taskId);
        message = "Installed";
        return true;
    }
    std::string where;
    FileStamp now;
    for (int i = 0; i < 30; i++)
    {
        if (target.Applied(&where, &now))
        {
            LogFmt(LOG_INFO, "Installed package confirmed: %s, %lld bytes.", where.c_str(), (long long)now.size);
            message = "Installed";
            if (verified)
                *verified = true;
            return true;
        }
        if (s_cancelCurrent.load())
            break;
        SleepMs(2000);
    }
    LogFmt(LOG_ERROR, "BGFT task %d finished (last error_result 0x%08X) but %s is %s (before: %lld bytes, mtime %lld; now: %lld bytes, mtime %lld).",
           taskId, (unsigned)lastError, target.paths[0].c_str(), now.size < 0 ? "missing" : now.size == 0 ? "empty" : "unchanged",
           (long long)target.before[0].size, (long long)target.before[0].mtime, (long long)now.size, (long long)now.mtime);
    message = "Install failed: the console did not apply the package; the file is kept";
    return false;
}

// Another queued task for the same title id (game, patch and DLC share it) may still need BGFT's files.
static bool QueueHasTitle(const std::string &titleId)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    for (const Item &q : s_queue)
        if (q.titleId == titleId)
            return true;
    return false;
}

// BGFT leaves /user/download/<id>/download0.dat (up to ~10 GB) after an install. Called only once the
// install is confirmed and BGFT dropped the task.
static void CleanupBgftFiles(const Item &item, const std::string &contentId)
{
    ContentIdParts parts = ParseContentId(contentId);
    std::string id = parts.ok ? parts.titleId : item.titleId;
    if (QueueHasTitle(id) || (!item.titleId.empty() && QueueHasTitle(item.titleId)))
    {
        LogFmt(LOG_INFO, "Cleanup: more tasks are queued for %s; BGFT's files stay for now.", id.c_str());
        return;
    }
    CleanupResult r = CleanBgftLeftovers("/user/download/", id);
    if (r.deleted.empty())
    {
        LogFmt(LOG_INFO, "Cleanup: no BGFT files to delete for %s.", id.c_str());
        return;
    }
    for (const std::string &path : r.deleted)
        LogFmt(LOG_INFO, "Cleanup: deleted %s", path.c_str());
    LogFmt(LOG_INFO, "Cleanup: %zu file(s), %lld bytes freed for %s.", r.deleted.size(), (long long)r.bytes, id.c_str());
}

// Follows sceAppInstUtilAppInstallPkg through sceAppInstUtilGetInstallProgress.
// AppInstUtil installs asynchronously: sceAppInstUtilAppInstallPkg returns at once. The install
// only counts as done when its progress reached 100%, or the installed package
// (/user/app/<id>/app.pkg for a game, /user/patch/<id>/patch.pkg for an update) has the package's
// size. Without that confirmation the task is not "installed" and the downloaded package is kept.
static bool WaitForAppInst(const std::string &contentId, const Item &item, int64_t pkgSize, std::string &message)
{
    std::string target;
    if (!item.titleId.empty() && item.kind != KIND_DLC)
        target = item.kind == KIND_UPDATES ? "/user/patch/" + item.titleId + "/patch.pkg" : "/user/app/" + item.titleId + "/app.pkg";
    int64_t start = NowMs(), lastChange = NowMs();
    int lastPercent = -1;
    int64_t lastSize = -1;

    while (!s_cancelCurrent.load())
    {
        int ret = 0;
        int percent = AppInstGetProgress(contentId, &ret);
        int64_t size = target.empty() ? -1 : FileSize(target);
        if (size >= 0 && pkgSize > 0 && size >= pkgSize)
        {
            LogFmt(LOG_INFO, "AppInstUtil: %s has the package's size (%lld): installed.", target.c_str(), (long long)size);
            message = "Installed";
            return true;
        }
        if (percent >= 0)
        {
            if (percent != lastPercent)
            {
                lastPercent = percent;
                lastChange = NowMs();
                SetInstallPercent(percent);
            }
            if (percent >= 100)
            {
                message = "Installed";
                return true;
            }
        }
        else if (size >= 0 && pkgSize > 0)
        {
            if (size != lastSize)
            {
                lastSize = size;
                lastChange = NowMs();
                SetInstallPercent((int)(size * 100 / pkgSize));
            }
        }
        else if (lastPercent >= 0 && target.empty())
        {
            // Progress was reported and is gone; nothing else to check (DLC): take it as finished.
            LogFmt(LOG_INFO, "AppInstUtil progress for %s ended at %d%%.", contentId.c_str(), lastPercent);
            message = "Installed";
            return true;
        }
        else if (lastPercent < 0 && lastSize < 0 && NowMs() - start > 120000)
        {
            LogFmt(LOG_WARN, "AppInstUtil: no progress and nothing installed after 2 min for %s.", contentId.c_str());
            message = "Install not confirmed: check Notifications (the package is kept)";
            return false;
        }
        if (NowMs() - lastChange > kInstallStallMs)
        {
            message = "No install progress for 15 min";
            return false;
        }
        SleepMs(500);
    }
    message = "Stopped following the install";
    return false;
}

// Signed self-update: always downloaded here (never BGFT web), checked against the signed
// manifest (size, sha256, content id) and only then installed.
static void RunSelfUpdate(const Item &item)
{
    std::string path = SELF_UPDATE_PKG;
    MkdirP("/data/FPKGi/");
    std::string hex, message;

    bool have = FileSize(path) == (int64_t)item.size && Sha256File(path, hex) && hex == item.expectSha256;
    if (!have)
    {
        unlink(path.c_str());
        SetPhase(PHASE_DOWNLOADING, "Downloading FPKGi V2 update...");
        if (!BeginDownload(item.url.c_str(), path.c_str()))
        {
            Finish(item, s_cancelCurrent.load() ? PHASE_CANCELLED : PHASE_FAILED, "Update download failed");
            return;
        }
        SetPhase(PHASE_INSTALLING, "Verifying update...");
        std::string reason;
        if (FileSize(path) != (int64_t)item.size)
            reason = "size differs from the signed manifest";
        else if (!IsValidPkgFile(path))
            reason = "not a PKG";
        else if (PkgContentId(path) != SELF_CONTENT_ID)
            reason = "content id is not FPKGi V2's";
        else if (!Sha256File(path, hex) || hex != item.expectSha256)
            reason = "sha256 differs from the signed manifest";
        if (!reason.empty())
        {
            unlink(path.c_str());
            LogFmt(LOG_ERROR, "Self-update rejected: %s (sha256 %s)", reason.c_str(), hex.c_str());
            Finish(item, PHASE_FAILED, TF("Update rejected: {0}", {reason}));
            return;
        }
    }
    LogFmt(LOG_INFO, "Self-update verified: sha256 %s matches the signed manifest.", hex.c_str());

    SetPhase(PHASE_INSTALLING, "Installing FPKGi V2 update...");
    bool installed = false;
    bool tried = false;
    if (g_config.installViaAppInst && InstallViaAppInstUtil(path, message) == 0)
    {
        tried = true;
        installed = WaitForAppInst(PkgContentId(path), item, FileSize(path), message);
    }
    if (!tried)
    {
        int taskId = -1;
        if (InstallLocalPkg(path, item.name, item.coverUrl, &taskId, message) == 0)
        {
            // The app replaces itself: nothing to compare on disk here.
            bool gone = false;
            installed = WaitForBgft(taskId, InstallTarget(), FileSize(path), message, &gone, nullptr);
        }
    }
    if (installed)
    {
        unlink(path.c_str());
        message = "Updated: restart FPKGi V2";
    }
    Finish(item, installed ? PHASE_DONE : PHASE_FAILED, message);
}

static void RunTask(const Item &item)
{
    if (item.selfUpdate)
    {
        RunSelfUpdate(item);
        return;
    }

    int64_t taskStart = NowMs();
    LogFmt(LOG_INFO, "Task start: [%s] %s (%s, %s) %s", item.titleId.c_str(), item.name.c_str(), KindLabel(item.kind),
           FormatBytes(item.size).c_str(), item.url.c_str());
    LogFmt(LOG_INFO, "Task start memory: %s", LibcMemoryReport().c_str());

    std::string message;

    if (!g_config.directDownload)
    {
        uint64_t free = 0, needed = SpaceNeededToInstall(item.size);
        if (item.size > 0 && FreeSpace(free, "web-install", needed) && RefuseForSpace(item, needed, free))
        {
            Finish(item, PHASE_FAILED, NeedsSpaceMessage(needed, free));
            return;
        }
        SetPhase(PHASE_INSTALLING, "Sending to the console's downloader...");
        int ret = InstallWebPkg(item.url, TaskTitle(item), item.titleId, item.coverUrl, message);
        Finish(item, ret == 0 ? PHASE_DONE : PHASE_FAILED, message);
        return;
    }

    std::string path = FindExisting(item);
    if (!path.empty())
        LogFmt(LOG_INFO, "Already downloaded: %s", path.c_str());
    else
    {
        path = TaskPackagePath(item);
        MkdirP(g_config.downloadPath);

        int64_t partial = FileSize(path + ".resume");
        uint64_t free = 0, needed = SpaceNeededToDownload(item.size, partial > 0 ? (uint64_t)partial : 0);
        if (item.size > 0 && FreeSpace(free, "before-download", needed) && RefuseForSpace(item, needed, free))
        {
            Finish(item, PHASE_FAILED, NeedsSpaceMessage(needed, free));
            return;
        }

        if (s_cancelCurrent.load())
        {
            Finish(item, PHASE_CANCELLED, "Cancelled");
            return;
        }

        SetPhase(PHASE_DOWNLOADING, partial > 0 ? "Resuming download..." : "Downloading...");
        int64_t dlStart = NowMs();
        std::string url = item.url;
        bool ok = BeginDownload(url.c_str(), path.c_str());
        if (!ok && !s_cancelCurrent.load() && !cancelDownload.load() && downloadLastHttpError.load() == 403 &&
            PortalIsPortalUrl(url))
        {
            // Signed portal links last 7 days (and die if the console is revoked): ask the list
            // again for a fresh link and continue (the .resume prefix is kept).
            HttpOptions probe;
            probe.keepErrorBody = true;
            probe.maxBytes = 64 * 1024;
            probe.timeoutSec = 20;
            std::string body;
            long code = 0;
            HttpFetch(url, body, probe, &code);
            std::string reason = PortalErrorMessage(code, body);
            LogFmt(LOG_WARN, "Package link refused (HTTP %ld, %s); refreshing the list.", code, reason.c_str());
            SetPhase(PHASE_DOWNLOADING, "Refreshing the download link...");
            std::string fresh;
            if (RefreshItemUrl(item, fresh) && fresh != url)
            {
                url = fresh;
                ok = BeginDownload(url.c_str(), path.c_str());
            }
            else if (!PortalStatus().empty())
            {
                Finish(item, PHASE_FAILED, PortalStatus());
                return;
            }
        }
        int64_t dlMs = NowMs() - dlStart;
        int64_t got = currentSize.load() - (partial > 0 ? partial : 0);
        LogFmt(LOG_INFO, "Phase download: %s in %lld ms (%s avg, %d connection(s), ranges=%d).", ok ? "ok" : "not finished",
               (long long)dlMs, dlMs > 0 ? FormatSpeedBytes(got * 1000.0 / dlMs).c_str() : "-",
               downloadConnectionsInUse.load(), downloadUsedRanges.load());

        if (!ok)
        {
            if (s_cancelCurrent.load() || cancelDownload.load())
            {
                if (g_config.deleteOnCancel)
                {
                    unlink((path + ".resume").c_str());
                    LogFmt(LOG_INFO, "deleteOnCancel: removed %s.resume", path.c_str());
                }
                Finish(item, PHASE_CANCELLED, g_config.deleteOnCancel ? "Cancelled" : "Cancelled (partial file kept)");
            }
            else
                Finish(item, PHASE_FAILED, "Download failed. Check the connection and try again");
            return;
        }

        if (!IsValidPkgFile(path))
        {
            std::string bad = path + ".bad";
            rename(path.c_str(), bad.c_str());
            Finish(item, PHASE_FAILED, "The download isn't a valid package");
            return;
        }
    }

    if (!g_config.installAfter)
    {
        Finish(item, PHASE_DONE, TF("Downloaded to {0}", {path}));
        return;
    }

    {
        // The pkg is on disk already; the console needs room to copy it besides (see install_paths.hpp).
        uint64_t free = 0, needed = SpaceNeededToInstall((uint64_t)FileSize(path));
        if (FreeSpace(free, "before-install", needed) && RefuseForSpace(item, needed, free))
        {
            Finish(item, PHASE_FAILED, NeedsSpaceMessage(needed, free) + " - " + T("the package is kept in Downloads"));
            return;
        }
    }
    SetPhase(PHASE_INSTALLING, "Installing...");
    int64_t installStart = NowMs();

    // The console's installers take the package path as a URL, so brackets and spaces may not be
    // safe. A plain name did not stop BGFT from returning 0x80990061, so the path is not the
    // confirmed cause. Install from a plain name in the same folder (a rename, same filesystem)
    // and put the usual name back afterwards if the file stays.
    std::string shownPath = path;
    if (path.find_first_of("[] #%?") != std::string::npos)
    {
        std::string plain = PlainPkgPath(g_config.downloadPath, PkgContentId(path), item.titleId, FileSize(path));
        int rc = rename(path.c_str(), plain.c_str());
        LogFmt(rc == 0 ? LOG_INFO : LOG_WARN, "Install from a plain path: rename %s -> %s: %d", path.c_str(), plain.c_str(), rc);
        if (rc == 0)
            path = plain;
    }
    bool installed = false;
    bool tried = false;
    bool viaBgft = false, bgftTaskGone = false, verifiedOnDisk = false;
    std::string contentIdForCleanup;

    if (g_config.installViaAppInst)
    {
        std::string contentId = PkgContentId(path);
        LogFmt(LOG_INFO, "Install method AppInstUtil, content id %s", contentId.c_str());
        int ret = InstallViaAppInstUtil(path, message);
        if (ret == 0)
        {
            tried = true;
            installed = WaitForAppInst(contentId, item, FileSize(path), message);
        }
        else
            LogFmt(LOG_WARN, "AppInstUtil install failed (%s); falling back to BGFT.", message.c_str());
    }

    if (!tried)
    {
        int taskId = -1;
        // Where the installed package must show up, and what was there before (an old patch.pkg must not pass for the new one).
        contentIdForCleanup = PkgContentId(path);
        InstallTarget target;
        target.paths = InstalledPkgPaths(item.kind, item.titleId, contentIdForCleanup);
        for (const std::string &t : target.paths)
            target.before.push_back(StampOf(t));
        int ret = InstallLocalPkg(path, TaskTitle(item), item.coverUrl, &taskId, message);
        // No automatic AppInstUtil fallback when BGFT refuses a package: it only moved the pkg
        // into place and left a game the console reports as corrupted. Keep the pkg and fail.
        if (ret == 0)
        {
            viaBgft = true;
            installed = WaitForBgft(taskId, target, FileSize(path), message, &bgftTaskGone, &verifiedOnDisk);
        }
        InstallerDropLink();
    }

    LogFmt(LOG_INFO, "Phase install: %s in %lld ms (%s).", installed ? "ok" : "failed",
           (long long)(NowMs() - installStart), message.c_str());

    if (installed && g_config.deleteAfter)
    {
        // Only once the install is confirmed finished (see WaitForAppInst / WaitForBgft).
        SleepMs(2000);
        int rc = unlink(path.c_str());
        LogFmt(LOG_INFO, "deleteAfter: unlink(%s) = %d", path.c_str(), rc);
    }
    else if (path != shownPath)
    {
        int rc = rename(path.c_str(), shownPath.c_str());
        LogFmt(LOG_INFO, "Package kept as %s: %d", shownPath.c_str(), rc);
    }

    // Only for a confirmed install whose BGFT task is gone or whose package was verified in place and
    // stable (the console keeps finished tasks listed); a failed one keeps everything for another try.
    if (installed && viaBgft && g_config.cleanupAfter && (bgftTaskGone || verifiedOnDisk))
        CleanupBgftFiles(item, contentIdForCleanup);

    LogFmt(LOG_INFO, "Task total: %lld ms.", (long long)(NowMs() - taskStart));
    if (installed)
        message = item.kind == KIND_UPDATES ? "Updated" : item.kind == KIND_DLC ? "Installed" : "Ready to play";
    Finish(item, installed ? PHASE_DONE : PHASE_FAILED, message);
}

static void Worker()
{
    while (true)
    {
        Item item;
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (s_queue.empty())
            {
                s_status.active = false;
                s_status.queued = 0;
                s_status.upcoming.clear();
            }
            else
            {
                item = s_queue.front();
                s_queue.pop_front();
                s_status.active = true;
                s_status.phase = PHASE_QUEUED;
                s_status.name = ShownTitle(item);
                s_status.titleId = item.titleId;
                s_status.coverUrl = item.coverUrl;
                s_status.url = item.url;
                s_status.message = T("Starting...");
                s_status.installPercent = -1;
                s_cancelCurrent = false;
                cancelDownload = false;
            }
        }

        if (item.url.empty())
        {
            SleepMs(200);
            continue;
        }
        RunTask(item);
    }
}

void TasksStart()
{
    if (s_started.exchange(true))
        return;
    if (!StartThread("task worker", Worker))
        s_started = false;
}

void TasksEnqueue(const Item &item)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!s_queuedUrls.insert(item.url).second)
        return;
    s_queue.push_back(item);
    LogFmt(LOG_INFO, "Queued: [%s] %s", item.titleId.c_str(), TaskTitle(item).c_str());
}

void TasksCancelCurrent()
{
    s_cancelCurrent = true;
    cancelDownload = true;
}

void TasksCancelAll()
{
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        for (auto &item : s_queue)
        {
            s_queuedUrls.erase(item.url);
            s_status.cancelled++;
        }
        s_queue.clear();
    }
    TasksCancelCurrent();
}

bool TasksBusy()
{
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_status.active || !s_queue.empty();
}

bool TasksIsQueued(const std::string &url)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_queuedUrls.count(url) != 0;
}

TaskStatus TasksGetStatus()
{
    TaskStatus status;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        status = s_status;
        status.queued = (int)s_queue.size();
        status.upcoming.clear();
        for (size_t i = 0; i < s_queue.size() && i < 4; i++)
            status.upcoming.push_back(ShownTitle(s_queue[i]));
    }
    if (status.phase == PHASE_DOWNLOADING)
    {
        status.downloaded = currentSize.load();
        status.total = totalFileSize.load();
        status.speedBps = downloadSpeedBps.load();
        status.connections = downloadConnectionsInUse.load();
    }
    return status;
}
