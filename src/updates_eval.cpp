#include "updates_eval.hpp"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// How the verdicts are reached (all inputs come from the catalog JSON + the console FW):
//  1. requiredFw = max(min_fw, FW tag in the URL/name like "_%5B11.00%5D_" or "[9.00]").
//     requiredFw > console FW                  -> NOT_FOR_FW (blocked).
//  2. Same title + version + build tag as an earlier usable entry -> DUPLICATE (first kept).
//  3. Version <= the version installed on the console           -> INSTALLED.
//     Version <= the base game package's own version             -> NOT_NEEDED.
//  4. PS4 patches are cumulative: only the highest usable version matters; older ones
//     -> NOT_NEEDED ("superseded").
//  5. Among the builds of that highest version one is chosen: same FW tag as the base game in
//     the catalog first, then a non-backport build, then the highest tag. It is NEEDED when it
//     matches the base game's build (or the base is unknown and it isn't a backport),
//     RECOMMENDED otherwise. The other builds are BACKPORT_NOT_NEEDED / NOT_NEEDED.

static std::string Decode(const std::string &s)
{
    std::string out;
    for (size_t i = 0; i < s.size(); i++)
    {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2]))
        {
            char hex[3] = {s[i + 1], s[i + 2], 0};
            out += (char)strtol(hex, nullptr, 16);
            i += 2;
        }
        else
            out += s[i];
    }
    return out;
}

static std::string Lower(std::string s)
{
    for (auto &c : s)
        c = (char)tolower((unsigned char)c);
    return s;
}

static std::string FileNameOf(const std::string &url)
{
    size_t q = url.find('?');
    std::string path = url.substr(0, q);
    size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

double ParseFwNumber(const std::string &text)
{
    const char *p = text.c_str();
    while (*p && !isdigit((unsigned char)*p))
        p++;
    if (!*p)
        return 0.0;
    double v = strtod(p, nullptr);
    return v > 0.0 && v < 100.0 ? v : 0.0;
}

double FwTagFromText(const std::string &raw)
{
    std::string text = Decode(raw);
    double best = 0.0;
    for (size_t i = 0; i < text.size(); i++)
    {
        if (text[i] != '[')
            continue;
        size_t close = text.find(']', i);
        if (close == std::string::npos)
            break;
        std::string inner = text.substr(i + 1, close - i - 1);
        // Exactly d.dd or dd.dd: "[UPD v1.18]" or "[EXAMPLE.COM]" are not FW tags.
        size_t dot = inner.find('.');
        bool ok = dot != std::string::npos && dot >= 1 && dot <= 2 && inner.size() - dot - 1 == 2;
        for (size_t k = 0; ok && k < inner.size(); k++)
            if (k != dot && !isdigit((unsigned char)inner[k]))
                ok = false;
        if (ok)
        {
            double v = strtod(inner.c_str(), nullptr);
            if (v > best)
                best = v;
        }
        i = close;
    }
    return best;
}

long VersionKey(const std::string &version)
{
    const char *p = version.c_str();
    while (*p && !isdigit((unsigned char)*p))
        p++;
    if (!*p)
        return -1;
    char *end = nullptr;
    long major = strtol(p, &end, 10);
    long minor = 0;
    if (end && *end == '.' && isdigit((unsigned char)end[1]))
    {
        // "1.5" means 1.50 on PS4 ("01.05" is 1.05), so take two digits.
        int d1 = end[1] - '0';
        int d2 = isdigit((unsigned char)end[2]) ? end[2] - '0' : 0;
        minor = d1 * 10 + d2;
    }
    if (major < 0 || major > 99)
        return -1;
    return major * 100 + minor;
}

long VersionFromText(const std::string &raw)
{
    std::string text = Decode(raw);
    for (size_t i = 0; i + 3 < text.size(); i++)
    {
        char c = text[i];
        if ((c == 'v' || c == 'V') && (i == 0 || !isalpha((unsigned char)text[i - 1])) &&
            isdigit((unsigned char)text[i + 1]))
        {
            size_t j = i + 1;
            while (j < text.size() && isdigit((unsigned char)text[j]))
                j++;
            if (j + 1 < text.size() && text[j] == '.' && isdigit((unsigned char)text[j + 1]))
                return VersionKey(text.substr(i + 1));
        }
    }
    return -1;
}

bool LooksLikeBackport(const std::string &name, const std::string &url, double tagFw, double consoleFw)
{
    std::string hay = Lower(name) + " " + Lower(Decode(FileNameOf(url)));
    if (hay.find("backport") != std::string::npos || hay.find("back port") != std::string::npos)
        return true;

    // "BP" as its own token: "_BP_", " BP ", "(BP)", "-BP."
    std::string upper = name + " " + Decode(FileNameOf(url));
    for (size_t i = 0; i + 1 < upper.size(); i++)
    {
        if (upper[i] == 'B' && upper[i + 1] == 'P')
        {
            bool leftOk = i == 0 || !isalnum((unsigned char)upper[i - 1]);
            bool rightOk = i + 2 >= upper.size() || !isalnum((unsigned char)upper[i + 2]);
            if (leftOk && rightOk)
                return true;
        }
    }

    // A build tagged for an older firmware than the console's ("[5.05]" on 11.00) is a backport.
    if (tagFw > 0.0 && consoleFw > 0.0 && tagFw + 0.001 < consoleFw)
        return true;
    return false;
}

bool IsInstallable(UpdateVerdict v)
{
    return v == UPD_NEEDED || v == UPD_RECOMMENDED;
}

const char *VerdictLabel(UpdateVerdict v)
{
    switch (v)
    {
    case UPD_NEEDED: return "Needed";
    case UPD_RECOMMENDED: return "Recommended";
    case UPD_INSTALLED: return "Installed";
    case UPD_NOT_NEEDED: return "Not needed";
    case UPD_BACKPORT_NOT_NEEDED: return "Backport (not needed)";
    case UPD_DUPLICATE: return "Duplicate";
    case UPD_NOT_FOR_FW: return "Not for your FW";
    }
    return "?";
}

int VerdictOrder(UpdateVerdict v)
{
    switch (v)
    {
    case UPD_NEEDED: return 0;
    case UPD_RECOMMENDED: return 1;
    case UPD_INSTALLED: return 2;
    case UPD_NOT_NEEDED: return 3;
    case UPD_BACKPORT_NOT_NEEDED: return 4;
    case UPD_DUPLICATE: return 5;
    case UPD_NOT_FOR_FW: return 6;
    }
    return 9;
}

std::string FormatVersionKey(long key)
{
    if (key < 0)
        return "?";
    char buf[32];
    snprintf(buf, sizeof(buf), "%ld.%02ld", key / 100, key % 100);
    return buf;
}

static std::string Fw(double v)
{
    char buf[16];
    snprintf(buf, sizeof(buf), "%.2f", v);
    return buf;
}

// The reason as a translation key + arguments; reason keeps the English text for the log.
static void SetReason(UpdateEval &e, const char *key, const std::vector<std::string> &args = std::vector<std::string>())
{
    e.reasonKey = key;
    e.reasonArgs = args;
    std::string text = key;
    for (size_t i = 0; i < args.size(); i++)
    {
        std::string mark = "{" + std::to_string(i) + "}";
        size_t at = text.find(mark);
        if (at != std::string::npos)
            text.replace(at, mark.size(), args[i]);
    }
    e.reason = text;
}

std::vector<UpdateEval> EvaluateUpdates(const std::vector<UpdateEntry> &updates, const BaseGameInfo &base,
                                        double consoleFw, const std::string &installedVersion)
{
    const size_t n = updates.size();
    std::vector<UpdateEval> result(n);
    std::vector<long> keys(n);
    std::vector<bool> usable(n, false);

    double baseTag = base.known ? FwTagFromText(base.url + " " + base.name) : 0.0;
    long baseKey = -1;
    if (base.known)
    {
        long fromUrl = VersionFromText(FileNameOf(base.url));
        long fromField = VersionKey(base.version);
        baseKey = fromUrl > fromField ? fromUrl : fromField;
    }
    long installedKey = installedVersion.empty() ? -1 : VersionKey(installedVersion);

    // 1. Firmware.
    for (size_t i = 0; i < n; i++)
    {
        const UpdateEntry &u = updates[i];
        UpdateEval &e = result[i];
        keys[i] = VersionKey(u.version);
        if (keys[i] < 0)
            keys[i] = VersionFromText(u.name + " " + FileNameOf(u.url));
        e.tagFw = FwTagFromText(FileNameOf(u.url) + " " + u.name);
        double minFw = ParseFwNumber(u.minFw);
        e.requiredFw = e.tagFw > minFw ? e.tagFw : minFw;
        e.backport = LooksLikeBackport(u.name, u.url, e.tagFw, consoleFw);

        if (consoleFw > 0.0 && e.requiredFw > consoleFw + 0.001)
        {
            e.verdict = UPD_NOT_FOR_FW;
            SetReason(e, "Needs FW {0}, console is on {1}", {Fw(e.requiredFw), Fw(consoleFw)});
            continue;
        }
        usable[i] = true;
    }

    // 2. Duplicates (same version and same build tag).
    for (size_t i = 0; i < n; i++)
    {
        if (!usable[i])
            continue;
        for (size_t j = 0; j < i; j++)
        {
            if (usable[j] && result[j].verdict != UPD_DUPLICATE && keys[j] == keys[i] &&
                fabs(result[j].tagFw - result[i].tagFw) < 0.001)
            {
                result[i].verdict = UPD_DUPLICATE;
                result[i].duplicateOf = (int)j;
                SetReason(result[i], "Same v{0} as another entry", {FormatVersionKey(keys[i])});
                usable[i] = false;
                break;
            }
        }
    }

    // 3. Already installed / base package already newer.
    for (size_t i = 0; i < n; i++)
    {
        if (!usable[i])
            continue;
        if (installedKey >= 0 && keys[i] >= 0 && keys[i] <= installedKey)
        {
            result[i].verdict = UPD_INSTALLED;
            SetReason(result[i], "Console already has v{0}", {FormatVersionKey(installedKey)});
            usable[i] = false;
        }
        else if (baseKey > 100 && keys[i] >= 0 && keys[i] <= baseKey)
        {
            result[i].verdict = UPD_NOT_NEEDED;
            SetReason(result[i], "Base game package is already v{0}", {FormatVersionKey(baseKey)});
            usable[i] = false;
        }
    }

    // 4. Cumulative patches: only the latest usable version.
    long latest = -1;
    for (size_t i = 0; i < n; i++)
        if (usable[i] && keys[i] > latest)
            latest = keys[i];

    for (size_t i = 0; i < n; i++)
    {
        if (usable[i] && keys[i] < latest)
        {
            result[i].verdict = UPD_NOT_NEEDED;
            SetReason(result[i], "Superseded by v{0} (updates are cumulative)", {FormatVersionKey(latest)});
            usable[i] = false;
        }
    }

    // 5. Pick the build of the latest version.
    int chosen = -1;
    double bestScore = -1.0;
    for (size_t i = 0; i < n; i++)
    {
        if (!usable[i])
            continue;
        const UpdateEval &e = result[i];
        double score;
        if (base.known && fabs(e.tagFw - baseTag) < 0.001)
            score = 3.0;
        else if (!e.backport)
            score = 2.0;
        else
            score = 1.0 + e.tagFw / 100.0;
        if (score > bestScore)
        {
            bestScore = score;
            chosen = (int)i;
        }
    }

    for (size_t i = 0; i < n; i++)
    {
        if (!usable[i])
            continue;
        UpdateEval &e = result[i];
        if ((int)i == chosen)
        {
            bool matchesBase = base.known && fabs(e.tagFw - baseTag) < 0.001;
            if (matchesBase)
            {
                e.verdict = UPD_NEEDED;
                if (e.tagFw > 0.0)
                    SetReason(e, "Latest update, same [{0}] build as the game", {Fw(e.tagFw)});
                else
                    SetReason(e, "Latest update for this game");
            }
            else if (!base.known && !e.backport)
            {
                e.verdict = UPD_NEEDED;
                SetReason(e, "Latest update for this game");
            }
            else
            {
                e.verdict = UPD_RECOMMENDED;
                if (e.backport)
                    SetReason(e, "Latest update, backport build [{0}]: only build available", {Fw(e.tagFw)});
                else
                    SetReason(e, "Latest update; build differs from the game in the list");
            }
        }
        else
        {
            e.verdict = e.backport ? UPD_BACKPORT_NOT_NEEDED : UPD_NOT_NEEDED;
            SetReason(e, "Another build of v{0} fits better", {FormatVersionKey(keys[i])});
        }
    }

    return result;
}
