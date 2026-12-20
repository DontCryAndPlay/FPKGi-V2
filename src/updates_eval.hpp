#pragma once

// Pure update evaluation (no console APIs): builds on the host for tests/updates_eval_test.

#include <string>
#include <vector>

struct UpdateEntry
{
    std::string url;
    std::string titleId;
    std::string name;
    std::string version; // "01.18"
    std::string minFw;   // "9.50", "None", "4.50+ / PS5"
    std::string region;
};

struct BaseGameInfo
{
    bool known = false; // the game itself is in the catalog (GAMES.json etc.)
    std::string url;
    std::string name;
    std::string version;
};

enum UpdateVerdict
{
    UPD_NEEDED,              // the update to install
    UPD_RECOMMENDED,         // latest usable, but build doesn't match the base game / base unknown
    UPD_INSTALLED,           // the console already has this version or newer
    UPD_NOT_NEEDED,          // superseded (updates are cumulative) or base already newer
    UPD_BACKPORT_NOT_NEEDED, // backport build when a better build of the same version exists
    UPD_DUPLICATE,           // same title + version + build as an earlier entry
    UPD_NOT_FOR_FW,          // needs a newer firmware than the console's: not installable
};

struct UpdateEval
{
    UpdateVerdict verdict = UPD_NOT_NEEDED;
    std::string reason;      // short explanation in English (log)
    std::string reasonKey;   // the same as a translation key with {0}, {1}... (UI: TFv(reasonKey, reasonArgs))
    std::vector<std::string> reasonArgs;
    double requiredFw = 0.0; // max(min_fw, [x.yy] tag)
    double tagFw = 0.0;      // [x.yy] / %5Bx.yy%5D tag in the URL or name, 0 if none
    bool backport = false;
    int duplicateOf = -1;    // index of the kept entry for UPD_DUPLICATE
};

double ParseFwNumber(const std::string &text);    // "9.50" -> 9.5, "None"/"" -> 0
double FwTagFromText(const std::string &text);    // "..._%5B11.00%5D_..." / "[9.00]" -> 11.0 / 9.0
long VersionKey(const std::string &version);      // "01.18" -> 118, "v10.05" -> 1005, invalid -> -1
long VersionFromText(const std::string &text);    // first "v1.18" in a URL/name -> 118, -1 if none
bool LooksLikeBackport(const std::string &name, const std::string &url, double tagFw, double consoleFw);
bool IsInstallable(UpdateVerdict v);             // NEEDED / RECOMMENDED ("Install needed updates")
const char *VerdictLabel(UpdateVerdict v);
int VerdictOrder(UpdateVerdict v);               // display order, lower first
std::string FormatVersionKey(long key);           // 118 -> "1.18"

// Evaluates every update of ONE title. consoleFw <= 0 means unknown (FW check skipped).
// installedVersion is the console's APP_VER for the title ("" if unknown / not installed).
std::vector<UpdateEval> EvaluateUpdates(const std::vector<UpdateEntry> &updates, const BaseGameInfo &base,
                                        double consoleFw, const std::string &installedVersion);
