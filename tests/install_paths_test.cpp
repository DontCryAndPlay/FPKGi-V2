// Host test for src/install_paths.cpp: where installed packages land, and BGFT's leftovers cleanup.
#include "../src/config.hpp"
#include "../src/install_paths.hpp"
#include "../src/kernel_statfs.hpp" // its static_asserts check the layout on the host too
#include "../src/util.hpp"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void LogFmt(int, const char *, ...) {} // util.cpp logs; nothing needed here

static int s_failed = 0;
#define CHECK(cond)                                                      \
    do                                                                   \
    {                                                                    \
        if (!(cond))                                                     \
        {                                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            s_failed++;                                                  \
        }                                                                \
    } while (0)

static void Write(const std::string &path, size_t bytes)
{
    FILE *f = fopen(path.c_str(), "wb");
    std::string data(bytes, 'x');
    fwrite(data.data(), 1, data.size(), f);
    fclose(f);
}

static bool Exists(const std::string &path)
{
    return access(path.c_str(), F_OK) == 0;
}

int main()
{
    const std::string cidGame = "EP0001-CUSA03455_00-GAMEGAMEGAMEGAME";
    const std::string cidDlc = "EP0001-CUSA03455_00-DLCPACK000000001";
    CHECK(cidGame.size() == 36 && cidDlc.size() == 36);

    // Free-space rule: God of War 38.7 GB (divisible by 4, so the quarters are exact).
    const uint64_t gow = 38701432832ULL, GB = 1000ULL * 1000 * 1000;
    CHECK(SpaceNeededToInstall(gow) == gow * 9 / 4 + 5 * GB);
    CHECK(SpaceNeededToInstall(gow) > 84800000000ULL); // the ~79 GiB free BGFT refused now fails the rule
    CHECK(SpaceNeededToDownload(gow, 0) == gow * 13 / 4 + 5 * GB);
    CHECK(SpaceNeededToDownload(gow, 10 * GB) == gow * 13 / 4 + 5 * GB - 10 * GB);
    CHECK(SpaceNeededToDownload(gow, gow * 2) == gow * 9 / 4 + 5 * GB); // a partial never counts above the pkg size
    CHECK(SpaceNeededToInstall(3) == 6 + 5 * GB);                         // 3 * 2.25 rounded down
    CHECK(SpaceNeededToInstall(0) == 5 * GB);

    ContentIdParts p = ParseContentId(cidDlc);
    CHECK(p.ok && p.titleId == "CUSA03455" && p.label == "DLCPACK000000001");
    CHECK(!ParseContentId("short").ok);
    CHECK(!ParseContentId("EP0001-CUSA03455X00-DLCPACK000000001").ok);
    CHECK(!ParseContentId("EP0001-NPXS20001_00-DLCPACK000000001").ok); // system titles are refused

    CHECK(SafeTitleId("CUSA03455") && SafeTitleId("PKGI13337"));
    CHECK(!SafeTitleId("NPXS20001") && !SafeTitleId("") && !SafeTitleId("../CUSA0345") && !SafeTitleId("cusa03455"));
    CHECK(!SafeTitleId("CUSA0345") && !SafeTitleId("CUSA034555") && !SafeTitleId("CUSAA3455"));

    auto first = [&](int kind, const std::string &id, const std::string &cid) {
        std::vector<std::string> v = InstalledPkgPaths(kind, id, cid);
        return v.empty() ? std::string() : v[0];
    };
    CHECK(first(KIND_GAMES, "CUSA03455", cidGame) == "/user/app/CUSA03455/app.pkg");
    CHECK(first(KIND_HOMEBREW, "PKGI13337", "") == "/user/app/PKGI13337/app.pkg");
    CHECK(first(KIND_UPDATES, "CUSA03455", cidGame) == "/user/patch/CUSA03455/patch.pkg");
    CHECK(first(KIND_DLC, "CUSA03455", cidDlc) == "/user/addcont/CUSA03455/DLCPACK000000001/ac.pkg");
    CHECK(InstalledPkgPaths(KIND_GAMES, "CUSA03455", cidGame)[1] == "/mnt/ext0/user/app/CUSA03455/app.pkg"); // extended storage
    CHECK(InstalledPkgPaths(KIND_DLC, "CUSA03455", cidDlc).size() == 2);
    CHECK(first(KIND_DLC, "CUSA03455", "").empty());          // the label is unknown without the content id
    CHECK(first(KIND_GAMES, "", "").empty());                 // no id at all
    CHECK(first(KIND_GAMES, "NPXS20001", "").empty());        // never a system title
    CHECK(first(KIND_THEMES, "CUSA03455", cidGame).empty());  // can't be checked
    // the content id's title wins over the catalog's
    CHECK(first(KIND_UPDATES, "CUSA99999", cidGame) == "/user/patch/CUSA03455/patch.pkg");

    FileStamp none, a, b;
    a.size = 100; a.mtime = 1000;
    b.size = 100; b.mtime = 1000;
    CHECK(InstallApplied(none, a));          // new file
    CHECK(!InstallApplied(a, b));            // same file: nothing was applied
    b.mtime = 2000;
    CHECK(InstallApplied(a, b));             // replaced
    b.mtime = 1000; b.size = 200;
    CHECK(InstallApplied(a, b));             // another size
    FileStamp empty; empty.size = 0; empty.mtime = 5;
    CHECK(!InstallApplied(none, empty));     // empty file
    CHECK(!InstallApplied(a, none));         // gone

    // Cleanup, in a scratch "/user/download".
    char tmpl[] = "/tmp/install_paths_XXXXXX";
    std::string root = mkdtemp(tmpl);
    mkdir((root + "/CUSA03455").c_str(), 0777);
    mkdir((root + "/NPXS20001").c_str(), 0777);
    mkdir((root + "/CUSA11111").c_str(), 0777);
    Write(root + "/CUSA03455/download0.dat", 4096);
    Write(root + "/CUSA03455/download0_info.dat", 100);
    Write(root + "/CUSA03455/other.dat", 50);
    Write(root + "/NPXS20001/download0.dat", 10);
    Write(root + "/NPXS20001/download0_info.dat", 10);
    Write(root + "/CUSA11111/download0_info.dat", 7);

    CleanupResult r = CleanBgftLeftovers(root, "NPXS20001");
    CHECK(r.deleted.empty() && r.bytes == 0 && Exists(root + "/NPXS20001/download0.dat"));
    r = CleanBgftLeftovers(root, "../CUSA03455");
    CHECK(r.deleted.empty());
    r = CleanBgftLeftovers(root, "CUSA03455");
    CHECK(r.deleted.size() == 2 && r.bytes == 4196);
    CHECK(!Exists(root + "/CUSA03455/download0.dat") && !Exists(root + "/CUSA03455/download0_info.dat"));
    CHECK(Exists(root + "/CUSA03455/other.dat"));                        // only BGFT's two files
    r = CleanBgftLeftovers(root + "/", "CUSA03455");                     // again, with a trailing slash: nothing left
    CHECK(r.deleted.empty() && r.bytes == 0);
    r = CleanBgftLeftovers(root + "/", "CUSA11111");                     // one of the two present
    CHECK(r.deleted.size() == 1 && r.bytes == 7);
    r = CleanBgftLeftovers(root, "CUSA22222");                           // no folder at all
    CHECK(r.deleted.empty());

    // Installed package watch after BGFT's 100%: new, complete, and unchanged on two checks in a row.
    {
        std::string app = root + "/patch.pkg", ext = root + "/ext_patch.pkg";
        Write(app, 300); // the old patch, there before the install
        std::vector<std::string> paths = {app, ext};
        std::vector<FileStamp> before = {StampOf(app), StampOf(ext)};
        ApplyWatch w;
        std::string where;
        CHECK(!w.Check(paths, before, 1000, &where, nullptr)); // only the old file
        CHECK(!w.Check(paths, before, 1000, &where, nullptr));
        Write(ext, 600);                                       // being written, too small
        CHECK(!w.Check(paths, before, 1000, &where, nullptr));
        Write(ext, 1200);                                      // complete: first sighting
        CHECK(!w.Check(paths, before, 1000, &where, nullptr));
        CHECK(where == ext);
        CHECK(w.Check(paths, before, 1000, &where, nullptr));  // same on the next check: accepted
        Write(ext, 1300);                                      // grew again: wait for another stable pair
        CHECK(!w.Check(paths, before, 1000, &where, nullptr));
        CHECK(w.Check(paths, before, 1000, &where, nullptr));
        ApplyWatch w2;
        std::vector<FileStamp> beforeNone = {FileStamp(), FileStamp()};
        unlink(ext.c_str());
        CHECK(!w2.Check(paths, beforeNone, 0, &where, nullptr)); // app.pkg is new to this watch (missing before)
        CHECK(w2.Check(paths, beforeNone, 0, &where, nullptr) && where == app);
    }

    // Installed DLCs, in a scratch addcont tree (internal + extended storage).
    {
        std::string in = root + "/addcont/", ex = root + "/ext0/addcont/";
        if (system(("mkdir -p " + in + "CUSA25359/FS22PSAGIFREEDLC " + in + "CUSA25359/EMPTYDLC00000001 " + ex +
                "CUSA25359/KUBOTAPACK000001 " + in + "NPXS20001/DLC0000000000001").c_str()) != 0)
            printf("mkdir failed\n");
        Write(in + "CUSA25359/FS22PSAGIFREEDLC/ac.pkg", 64);
        Write(in + "CUSA25359/EMPTYDLC00000001/ac.pkg", 0); // empty: not installed
        Write(ex + "CUSA25359/KUBOTAPACK000001/ac.pkg", 64);
        Write(in + "NPXS20001/DLC0000000000001/ac.pkg", 64);
        std::vector<std::string> labels = {"FS22PSAGIFREEDLC", "EMPTYDLC00000001", "KUBOTAPACK000001", "NOTINSTALLED0001", "../../x"};
        std::set<std::string> got = InstalledDlcLabels("CUSA25359", labels, {in, ex});
        CHECK(got.size() == 2 && got.count("FS22PSAGIFREEDLC") && got.count("KUBOTAPACK000001"));
        CHECK(InstalledDlcLabels("CUSA25359", labels, {in}).size() == 1);
        CHECK(InstalledDlcLabels("CUSA11111", labels, {in, ex}).empty());       // no folder
        CHECK(InstalledDlcLabels("NPXS20001", {"DLC0000000000001"}, {in}).empty()); // never a system title
        CHECK(AddcontRoots().size() == 1 || AddcontRoots()[0] == "/user/addcont/");
    }

    // A package's content id can't take the download anywhere but the downloads folder: a 114-byte "package" whose content id climbs out
    // of it and names an installed game's app.pkg (the rename of tasks.cpp must not touch the victim).
    {
        auto pkgWith = [&](const std::string &path, const std::string &cid) {
            std::string bytes(0x40 + 0x24 + 14, 0);
            memcpy(&bytes[0], "\x7F" "CNT", 4);
            memcpy(&bytes[0x40], cid.data(), cid.size() < 0x24 ? cid.size() : 0x24);
            FILE *f = fopen(path.c_str(), "wb");
            fwrite(bytes.data(), 1, bytes.size(), f);
            fclose(f);
        };
        auto slurp = [&](const std::string &path) {
            char buf[64] = {0};
            FILE *f = fopen(path.c_str(), "rb");
            if (f)
            {
                size_t n = fread(buf, 1, sizeof(buf) - 1, f);
                buf[n] = 0;
                fclose(f);
            }
            return std::string(buf);
        };
        std::string dir = root + "/data/FPKGi/downloads/", victim = root + "/user/app/CUSA12345/app.pkg";
        if (system(("mkdir -p " + dir + " " + root + "/user/app/CUSA12345").c_str()) != 0)
            printf("mkdir failed\n");
        const std::string evil = "../../..//////user/app/CUSA12345/app";
        CHECK(evil.size() == 36);
        const char *ids[] = {evil.c_str(), "EP0001-CUSA03455_00-GAMEGAMEGAMEGAM/", "\x01P0001-CUSA03455_00-GAMEGAMEGAMEGAME"};
        for (const char *id : ids)
        {
            std::string path = dir + "[CUSA99999] Some Game.pkg";
            pkgWith(path, id);
            FILE *v = fopen(victim.c_str(), "wb");
            fwrite("victim", 1, 6, v);
            fclose(v);
            CHECK(PkgContentId(path).empty());
            std::string plain = PlainPkgPath(dir, PkgContentId(path), "CUSA99999", FileSize(path));
            CHECK(plain == dir + "CUSA99999-114.pkg");
            CHECK(plain.compare(0, dir.size(), dir) == 0 && plain.find('/', dir.size()) == std::string::npos);
            CHECK(rename(path.c_str(), plain.c_str()) == 0);
            CHECK(slurp(victim) == "victim" && Exists(plain));
            unlink(plain.c_str());
        }
        // a catalog title id that is a path doesn't get there by the fallback name either
        CHECK(PlainPkgPath(dir, "", "../../../user/app/CUSA12345/app", 114) == dir + "pkg-114.pkg");
        CHECK(PlainPkgPath(dir, "../../..//////user/app/CUSA12345/app", "", 7) == dir + "pkg-7.pkg");
        CHECK(PlainPkgPath(dir, cidGame, "CUSA03455", 7) == dir + cidGame + ".pkg");
        // a real package still keeps its content id
        std::string good = dir + "[PKGI13337] FPKGi.pkg";
        pkgWith(good, "ED1633-PKGI13337_00-0000000000000000");
        CHECK(PkgContentId(good) == "ED1633-PKGI13337_00-0000000000000000");
        CHECK(PkgContentId(dir + "missing.pkg").empty());
        std::string bad = dir + "notpkg.pkg";
        pkgWith(bad, "ED1633-PKGI13337_00-0000000000000000");
        FILE *nf = fopen(bad.c_str(), "r+b");
        fwrite("MZ", 1, 2, nf);
        fclose(nf);
        CHECK(PkgContentId(bad).empty());
        CHECK(PlainTitleId("CUSA12345") && PlainTitleId("A") && PlainTitleId("0123456789ABCDEF"));
        CHECK(!PlainTitleId("") && !PlainTitleId("0123456789ABCDEFG") && !PlainTitleId("../x") && !PlainTitleId("cusa12345") &&
              !PlainTitleId("CUSA 12345") && !PlainTitleId(std::string("CUSA\0" "1", 6)));
    }

    CHECK(ValidContentId("ED1633-PKGI13337_00-0000000000000000") && ValidContentId(cidGame) && ValidContentId(cidDlc));
    CHECK(ValidContentId("UP0001-CUSA00419_00-GTAVDIGITALDOWNL"));
    CHECK(!ValidContentId("") && !ValidContentId("EP0001-CUSA03455_00-GAMEGAMEGAMEGAM") && !ValidContentId(cidGame + "X"));
    CHECK(!ValidContentId("ep0001-CUSA03455_00-GAMEGAMEGAMEGAME") && !ValidContentId("EP0001-CUSA03455_00-GAMEGAMEGAMEGAMe"));
    CHECK(!ValidContentId("EP0001-CUSA03455_0A-GAMEGAMEGAMEGAME") && !ValidContentId("EP0001_CUSA03455_00-GAMEGAMEGAMEGAME"));
    CHECK(!ValidContentId("EP0001-CUSA03455-00-GAMEGAMEGAMEGAME") && !ValidContentId("EP0001-CUSA03455_00_GAMEGAMEGAMEGAME"));
    CHECK(!ValidContentId("EP0001-CUSA03455_00-GAME/AMEGAMEGAME") && !ValidContentId("../../..//////user/app/CUSA12345/app"));
    CHECK(!ValidContentId("EP0001-CUSA03455_00-GAMEGAMEGAME GAM") && !ValidContentId(std::string("EP0001-CUSA03455_00-GAMEGAMEGAME\0" "GA", 36)));

    if (system(("rm -rf " + root).c_str()) != 0)
        printf("could not remove %s\n", root.c_str());
    printf(s_failed ? "install_paths: %d FAILED\n" : "install_paths: all ok\n", s_failed);
    return s_failed ? 1 : 0;
}
