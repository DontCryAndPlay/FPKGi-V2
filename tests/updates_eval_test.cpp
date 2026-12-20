// Host test: prints the verdict of every update in updates_eval_case.json, per title,
// for a few console firmwares. Build/run: tests/run_tests.sh
#include "../src/json.hpp"
#include "../src/updates_eval.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <map>
#include <string>
#include <vector>

static bool Load(const char *path, JValue &doc)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    std::string text;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
        text.append(buf, n);
    fclose(f);
    std::string err;
    if (!JsonParse(text.data(), text.size(), doc, &err))
    {
        fprintf(stderr, "%s: %s\n", path, err.c_str());
        return false;
    }
    return true;
}

int main(int argc, char **argv)
{
    const char *updatesPath = argc > 1 ? argv[1] : "tests/updates_eval_case.json";
    const char *gamesPath = argc > 2 ? argv[2] : "tests/games_case.json";

    JValue updates, games;
    if (!Load(updatesPath, updates))
        return 1;
    bool haveGames = Load(gamesPath, games);

    std::map<std::string, std::vector<UpdateEntry>> byTitle;
    const JValue *data = updates.Get("DATA");
    for (size_t i = 0; data && i < data->items.size(); i++)
    {
        const JValue &v = data->items[i];
        UpdateEntry e;
        e.url = data->keys[i];
        e.titleId = v.Get("title_id") ? v.Get("title_id")->Str() : "";
        e.name = v.Get("name") ? v.Get("name")->Str() : "";
        e.version = v.Get("version") ? v.Get("version")->Str() : "";
        e.minFw = v.Get("min_fw") ? v.Get("min_fw")->Str() : "";
        e.region = v.Get("region") ? v.Get("region")->Str() : "";
        byTitle[e.titleId].push_back(e);
    }

    std::map<std::string, BaseGameInfo> bases;
    const JValue *gdata = haveGames ? games.Get("DATA") : nullptr;
    for (size_t i = 0; gdata && i < gdata->items.size(); i++)
    {
        const JValue &v = gdata->items[i];
        BaseGameInfo b;
        b.known = true;
        b.url = gdata->keys[i];
        b.name = v.Get("name") ? v.Get("name")->Str() : "";
        b.version = v.Get("version") ? v.Get("version")->Str() : "";
        std::string tid = v.Get("title_id") ? v.Get("title_id")->Str() : "";
        if (!bases.count(tid))
            bases[tid] = b;
    }

    const double fws[] = {9.00, 11.00, 12.02};
    int failures = 0;
    for (double fw : fws)
    {
        printf("=== Console FW %.2f ===\n", fw);
        for (auto &kv : byTitle)
        {
            BaseGameInfo base = bases.count(kv.first) ? bases[kv.first] : BaseGameInfo();
            std::vector<UpdateEval> ev = EvaluateUpdates(kv.second, base, fw, "");
            int installable = 0;
            for (size_t i = 0; i < ev.size(); i++)
            {
                printf("  %-10s %-28s v%-6s req %.2f tag %.2f bp=%d  %-22s %s\n", kv.first.c_str(),
                       kv.second[i].name.substr(0, 28).c_str(), kv.second[i].version.c_str(), ev[i].requiredFw,
                       ev[i].tagFw, ev[i].backport, VerdictLabel(ev[i].verdict), ev[i].reason.c_str());
                installable += IsInstallable(ev[i].verdict);
            }
            // Portal v2 lists drop the "[UPD vX] " prefix: verdicts must not change.
            std::vector<UpdateEntry> stripped = kv.second;
            for (auto &u : stripped)
                if (!u.name.empty() && u.name[0] == '[' && u.name.find("] ") != std::string::npos)
                    u.name = u.name.substr(u.name.find("] ") + 2);
            std::vector<UpdateEval> ev2 = EvaluateUpdates(stripped, base, fw, "");
            for (size_t i = 0; i < ev.size(); i++)
                if (ev2[i].verdict != ev[i].verdict)
                {
                    printf("  !! %s verdict changes without the name prefix\n", kv.first.c_str());
                    failures++;
                }
            // Invariant: never more than one installable update per title.
            if (installable > 1)
            {
                printf("  !! %s has %d installable updates\n", kv.first.c_str(), installable);
                failures++;
            }
        }
    }

    // Synthetic: two builds of v1.10 (one backport) plus an older v1.05; base game untagged.
    {
        std::vector<UpdateEntry> u(3);
        u[0].url = "http://x/Game_CUSA00001_v1.10_%5B5.05%5D_BP.pkg"; u[0].version = "01.10"; u[0].minFw = "5.05";
        u[1].url = "http://x/Game_CUSA00001_v1.10.pkg"; u[1].version = "01.10"; u[1].minFw = "9.00";
        u[2].url = "http://x/Game_CUSA00001_v1.05.pkg"; u[2].version = "01.05"; u[2].minFw = "5.05";
        BaseGameInfo b; b.known = true; b.url = "http://x/Game_CUSA00001_v1.00.pkg"; b.version = "01.00";
        std::vector<UpdateEval> ev = EvaluateUpdates(u, b, 11.00, "");
        printf("synthetic: %s | %s | %s\n", VerdictLabel(ev[0].verdict), VerdictLabel(ev[1].verdict), VerdictLabel(ev[2].verdict));
        if (ev[0].verdict != UPD_BACKPORT_NOT_NEEDED || ev[1].verdict != UPD_NEEDED || ev[2].verdict != UPD_NOT_NEEDED)
            failures++, printf("!! synthetic backport case\n");
        ev = EvaluateUpdates(u, b, 11.00, "01.10");
        if (ev[1].verdict != UPD_INSTALLED)
            failures++, printf("!! installed case\n");
    }

    // Spot checks.
    if (VersionKey("01.18") != 118 || VersionKey("10.05") != 1005 || VersionKey("1.5") != 150)
        failures++, printf("!! VersionKey\n");
    if (FwTagFromText("Farming.Simulator.22_CUSA25359_v1.30_%5B11.00%5D_X.pkg") != 11.0 ||
        FwTagFromText("[UPD v1.18] 7 Days") != 0.0 || FwTagFromText("%5BEXAMPLE.COM%5D-EP6444") != 0.0)
        failures++, printf("!! FwTagFromText\n");
    if (ParseFwNumber("None") != 0.0 || ParseFwNumber("4.50+ / PS5") != 4.5)
        failures++, printf("!! ParseFwNumber\n");

    printf(failures ? "FAILED (%d)\n" : "OK\n", failures);
    return failures ? 1 : 0;
}
