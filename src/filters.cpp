#include "filters.hpp"

#ifndef FILTERS_PURE
#include "config.hpp"
#include "content.hpp"
#include "http.hpp"
#include "i18n.hpp"
#include "log.hpp"
#include "threads.hpp"
#include "util.hpp"

#include <atomic>
#include <memory>
#include <mutex>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

namespace
{
std::string LowerAscii(std::string s)
{
    for (char &c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

std::string TrimWs(const std::string &s)
{
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ')
        a++;
    while (b > a && (unsigned char)s[b - 1] <= ' ')
        b--;
    return s.substr(a, b - a);
}

std::string StrOf(const JValue *v)
{
    if (!v || (v->type != JValue::String && v->type != JValue::Number))
        return "";
    return TrimWs(v->s);
}

// First number in text at or after *pos (digits only), -1 if none; *pos ends after it.
long NextNumber(const std::string &text, size_t *pos)
{
    size_t i = *pos;
    while (i < text.size() && !(text[i] >= '0' && text[i] <= '9'))
        i++;
    if (i == text.size())
    {
        *pos = i;
        return -1;
    }
    long n = 0;
    for (; i < text.size() && text[i] >= '0' && text[i] <= '9'; i++)
        if (n < 100000)
            n = n * 10 + (text[i] - '0');
    *pos = i;
    return n;
}

void AppendUtf8(std::string &out, unsigned cp)
{
    if (cp < 0x80)
        out += (char)cp;
    else if (cp < 0x800)
    {
        out += (char)(0xC0 | (cp >> 6));
        out += (char)(0x80 | (cp & 0x3F));
    }
    else if (cp < 0x10000)
    {
        out += (char)(0xE0 | (cp >> 12));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    }
    else
    {
        out += (char)(0xF0 | (cp >> 18));
        out += (char)(0x80 | ((cp >> 12) & 0x3F));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    }
}

bool Has(const std::string &folded, const char *needle) { return folded.find(needle) != std::string::npos; }

void SplitWords(const std::string &text, std::vector<std::string> &out)
{
    size_t start = 0;
    while (start < text.size())
    {
        size_t sp = text.find(' ', start);
        if (sp == std::string::npos)
            sp = text.size();
        if (sp > start)
            out.push_back(text.substr(start, sp - start));
        start = sp + 1;
    }
}

std::string JoinField(const std::vector<std::string> &list)
{
    std::string out;
    for (auto &s : list)
    {
        std::string clean = s;
        for (char &c : clean)
            if (c == '\t' || c == '\n' || c == '\r' || c == '|')
                c = ' ';
        if (!out.empty())
            out += '|';
        out += TrimWs(clean);
    }
    return out;
}
} // namespace

int AgeYears(const std::string &rating)
{
    std::string lower = LowerAscii(TrimWs(rating));
    if (lower.empty())
        return -1;
    if (lower.compare(0, 4, "cero") == 0)
    {
        std::string rest = TrimWs(lower.substr(4));
        return rest == "a" ? 0 : rest == "b" ? 12 : rest == "c" ? 15 : rest == "d" ? 17 : rest == "z" ? 18 : -1;
    }
    bool esrb = lower.compare(0, 4, "esrb") == 0;
    std::string rest = esrb ? TrimWs(lower.substr(4)) : lower;
    if (Has(rest, "pending") || rest == "rp")
        return -1;
    size_t pos = 0;
    long n = NextNumber(rest, &pos);
    if (n >= 0)
        return n <= 21 ? (int)n : -1;
    if (Has(rest, "early childhood") || rest == "ec")
        return 3;
    if (Has(rest, "adults only") || rest == "ao")
        return 18;
    if (Has(rest, "mature") || rest == "m")
        return 17;
    if (Has(rest, "teen") || rest == "t")
        return 13;
    if (Has(rest, "everyone") || rest == "e")
        return 6;
    if (rest == "all" || Has(rest, "all ages"))
        return 0;
    return -1;
}

bool ParsePlayers(const std::string &players, int &lo, int &hi)
{
    size_t pos = 0;
    long a = NextNumber(players, &pos);
    if (a <= 0 || a > 999)
        return false;
    long b = NextNumber(players, &pos);
    lo = (int)a;
    hi = b >= a && b <= 999 ? (int)b : (int)a;
    return true;
}

std::string FoldText(const std::string &text)
{
    // U+0100..U+017F (Latin Extended-A: Polish, Turkish, Czech...) without their marks.
    static const char kExtA[] = "aaaaaaccccccccdd"
                                "ddeeeeeeeeeegggg"
                                "gggghhhhiiiiiiii"
                                "iiiijjkkklllllll"
                                "lllnnnnnnnnnoooo"
                                "oooorrrrrrssssss"
                                "ssttttttuuuuuuuu"
                                "uuuuwwyyyzzzzzzs";
    // U+00C0..U+00FF; '_' = not a letter (multiplication / division signs).
    static const char kLatin1[] = "aaaaaaaceeeeiiii"
                                  "dnooooo_ouuuuyts"
                                  "aaaaaaaceeeeiiii"
                                  "dnooooo_ouuuuyty";
    std::string out;
    bool space = true;
    auto put = [&](const std::string &s) {
        out += s;
        space = false;
    };
    auto gap = [&]() {
        if (!space)
            out += ' ';
        space = true;
    };
    for (size_t i = 0; i < text.size();)
    {
        unsigned char c = (unsigned char)text[i];
        if (c < 0x80)
        {
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
                put(std::string(1, (char)c));
            else if (c >= 'A' && c <= 'Z')
                put(std::string(1, (char)(c - 'A' + 'a')));
            else if (c != '\'')
                gap(); // apostrophes stay inside the word: "Assassin's" = "assassins"

            i++;
            continue;
        }
        int len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        if (i + len > text.size())
            break;
        unsigned cp = len == 1 ? c : len == 2 ? (c & 0x1F) : len == 3 ? (c & 0x0F) : (c & 0x07);
        for (int k = 1; k < len; k++)
            cp = (cp << 6) | ((unsigned char)text[i + k] & 0x3F);
        i += len;
        if (cp >= 0xC0 && cp <= 0xFF)
        {
            char f = kLatin1[cp - 0xC0];
            if (f == '_')
                gap();
            else
                put(cp == 0xC6 || cp == 0xE6 ? "ae" : cp == 0xDF ? "ss" : std::string(1, f));
        }
        else if (cp >= 0x100 && cp <= 0x17F)
            put(std::string(1, kExtA[cp - 0x100]));
        else if (cp == 0x2019 || cp == 0x2018 || cp == 0xB4 || cp == 0x2122 || cp == 0xAE || cp == 0xA9)
            ; // apostrophes and marks inside words: "Assassin’s" = "assassins", "Tom Clancy’s®"
        else if ((cp >= 0x2010 && cp <= 0x2015) || cp == 0xA0 || cp == 0x3000 || cp == 0x30FB || cp == 0xB7 || (cp >= 0xA1 && cp <= 0xBF))
            gap(); // dashes, non-breaking / ideographic spaces, middle dots, other Latin-1 signs
        else
        {
            if (cp >= 0x410 && cp <= 0x42F)
                cp += 0x20; // Cyrillic capitals
            else if (cp >= 0x400 && cp <= 0x40F)
                cp += 0x50;
            std::string s;
            AppendUtf8(s, cp);
            put(s);
        }
    }
    if (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

bool TextMatches(const std::string &query, const std::string &name, const std::string &titleId)
{
    std::vector<std::string> words;
    SplitWords(FoldText(query), words);
    if (words.empty())
        return true;
    std::string hay = FoldText(name) + " " + FoldText(titleId);
    for (auto &w : words)
        if (hay.find(w) == std::string::npos)
            return false;
    return true;
}

int FeaturesOf(const std::vector<std::string> &features)
{
    if (features.empty())
        return -1;
    int bits = 0;
    for (auto &line : features)
    {
        std::string f = " " + FoldText(line) + " ";
        if (Has(f, "online") || Has(f, "en ligne") || Has(f, "en linea") || Has(f, "cevrimici") || Has(f, "онлайн") ||
            Has(f, "オンライン") || Has(f, "온라인") || Has(f, "在线") || Has(f, "線上") || Has(f, "联机") || Has(f, "連線"))
            bits |= FEAT_ONLINE;
        if (Has(f, "coop") || Has(f, " co op") || Has(f, "cooperat") || Has(f, "kooperat") || Has(f, "koop") || Has(f, "кооп") ||
            Has(f, "協力") || Has(f, "협동") || Has(f, "合作"))
            bits |= FEAT_COOP;
        if (Has(f, " vr ") || Has(f, " vr2 ") || Has(f, "playstation vr"))
            bits |= FEAT_VR;
    }
    return bits;
}

FilterMeta FilterMetaFrom(const GameMeta &m)
{
    FilterMeta f;
    f.genres = m.genres;
    double stars = atof(m.starRating.c_str());
    if (stars > 0 && stars <= 5)
        f.rating = stars;
    f.age = AgeYears(m.ageRating);
    int lo, hi;
    if (ParsePlayers(m.players, lo, hi))
    {
        f.playersLo = lo;
        f.playersHi = hi;
    }
    f.features = FeaturesOf(m.features);
    return f;
}

void FilterMetaMerge(FilterMeta &into, const FilterMeta &from)
{
    if (into.genres.empty())
        into.genres = from.genres;
    if (into.rating < 0)
        into.rating = from.rating;
    if (into.age < 0)
        into.age = from.age;
    if (into.playersHi == 0)
    {
        into.playersLo = from.playersLo;
        into.playersHi = from.playersHi;
    }
    if (into.features < 0)
        into.features = from.features;
}

FilterResult FilterMatch(const FilterState &f, const std::string &name, const std::string &titleId, const FilterMeta &meta)
{
    if (!TextMatches(f.text, name, titleId))
        return FILTER_NO;
    bool missing = false, failed = false;
    if (!f.genres.empty())
    {
        if (meta.genres.empty())
            missing = true;
        else
        {
            bool any = false;
            for (auto &want : f.genres)
                for (auto &have : meta.genres)
                    if (FoldText(want) == FoldText(have))
                        any = true;
            failed |= !any;
        }
    }
    if (f.minRating > 0)
    {
        if (meta.rating < 0)
            missing = true;
        else
            failed |= meta.rating + 0.005 < f.minRating;
    }
    if (f.maxAge > 0)
    {
        if (meta.age < 0)
            missing = true;
        else
            failed |= meta.age > f.maxAge;
    }
    if (f.modes & (MODE_SINGLE | MODE_LOCAL))
    {
        if (meta.playersHi == 0)
            missing = true;
        else
        {
            if (f.modes & MODE_SINGLE)
                failed |= meta.playersLo > 1;
            if (f.modes & MODE_LOCAL)
                failed |= meta.playersHi < 2;
        }
    }
    if (f.modes & (MODE_ONLINE | MODE_COOP | MODE_VR))
    {
        if (meta.features < 0)
            missing = true;
        else
        {
            if (f.modes & MODE_ONLINE)
                failed |= !(meta.features & FEAT_ONLINE);
            if (f.modes & MODE_COOP)
                failed |= !(meta.features & FEAT_COOP);
            if (f.modes & MODE_VR)
                failed |= !(meta.features & FEAT_VR);
        }
    }
    return failed ? FILTER_NO : missing ? FILTER_NO_DATA : FILTER_YES;
}

bool ParseFilterIndex(const std::string &body, const std::string &lang, std::map<std::string, FilterMeta> &out)
{
    JValue doc;
    if (!JsonParse(body.data(), body.size(), doc, nullptr) || !doc.IsObject())
        return false;
    const JValue *titles = doc.Get("titles");
    if (!titles || !titles->IsObject())
        titles = &doc;
    for (size_t i = 0; i < titles->keys.size(); i++)
    {
        const JValue &e = titles->items[i];
        std::string id = titles->keys[i];
        if (!e.IsObject() || id.size() < 9 || id.size() > 12)
            continue;
        for (char &c : id)
            if (c >= 'a' && c <= 'z')
                c = (char)(c - 'a' + 'A');
        GameMeta m = MetaFromJson(e, lang);
        if (m.starRating.empty())
        {
            double stars = atof(StrOf(e.Get("rating")).c_str());
            if (stars > 0 && stars <= 5)
            {
                char buf[16];
                snprintf(buf, sizeof(buf), "%.2f", stars);
                m.starRating = buf;
            }
        }
        FilterMeta f = FilterMetaFrom(m);
        if (!f.Empty())
            out[id] = f;
    }
    return true;
}

std::string FilterMetaLine(const std::string &titleId, const FilterMeta &m)
{
    char nums[96];
    snprintf(nums, sizeof(nums), "%.2f\t%d\t%d\t%d\t%d", m.rating, m.age, m.playersLo, m.playersHi, m.features);
    return titleId + "\t" + JoinField(m.genres) + "\t" + nums;
}

bool ParseFilterMetaLine(const std::string &line, std::string &titleId, FilterMeta &m)
{
    std::vector<std::string> cols;
    size_t start = 0;
    for (;;)
    {
        size_t tab = line.find('\t', start);
        cols.push_back(line.substr(start, tab == std::string::npos ? std::string::npos : tab - start));
        if (tab == std::string::npos)
            break;
        start = tab + 1;
    }
    if (cols.size() != 7 || cols[0].empty())
        return false;
    titleId = cols[0];
    m = FilterMeta();
    size_t gs = 0;
    while (!cols[1].empty() && gs <= cols[1].size())
    {
        size_t bar = cols[1].find('|', gs);
        std::string g = TrimWs(cols[1].substr(gs, bar == std::string::npos ? std::string::npos : bar - gs));
        if (!g.empty())
            m.genres.push_back(g);
        if (bar == std::string::npos)
            break;
        gs = bar + 1;
    }
    m.rating = atof(cols[2].c_str());
    if (!(m.rating > 0 && m.rating <= 5))
        m.rating = -1;
    m.age = atoi(cols[3].c_str());
    m.playersLo = atoi(cols[4].c_str());
    m.playersHi = atoi(cols[5].c_str());
    m.features = atoi(cols[6].c_str());
    if (m.age < -1 || m.age > 21)
        m.age = -1;
    if (m.playersHi < m.playersLo || m.playersLo < 0)
        m.playersLo = m.playersHi = 0;
    if (m.features < -1 || m.features > 7)
        m.features = -1;
    return true;
}

#ifndef FILTERS_PURE
namespace
{
const char *kIndexFile = FPKGI_DIR "meta/index.json";
const char *kIndexUrlFile = FPKGI_DIR "meta/index.url"; // the URL index.json came from
const char *kLocalFile = FPKGI_DIR "meta/filters.txt";
const long kIndexTtl = 24L * 3600;
const size_t kIndexMaxBytes = 8 * 1024 * 1024;

std::mutex s_lock;
std::shared_ptr<const std::map<std::string, FilterMeta>> s_index; // replaced whole, read under the lock
std::map<std::string, FilterMeta> s_local;
bool s_localLoaded = false;
std::atomic<unsigned> s_generation(1);
bool s_started = false;
std::string s_startedUrl, s_startedLang;

std::string IndexUrl(const std::string &base)
{
    std::string b = base;
    while (!b.empty() && b.back() == '/')
        b.pop_back();
    return b + "/index.json";
}

void LoadLocalLocked()
{
    s_localLoaded = true;
    std::string text;
    if (!ReadWholeFile(kLocalFile, text))
        return;
    size_t start = 0;
    while (start < text.size() && s_local.size() < 20000)
    {
        size_t nl = text.find('\n', start);
        std::string id;
        FilterMeta m;
        if (ParseFilterMetaLine(text.substr(start, nl == std::string::npos ? std::string::npos : nl - start), id, m))
            s_local[id] = m;
        if (nl == std::string::npos)
            break;
        start = nl + 1;
    }
}

void IndexWorker(std::string base, std::string lang)
{
    std::string url = IndexUrl(base), body, cachedUrl;
    ReadWholeFile(kIndexUrlFile, cachedUrl);
    int64_t mtime = FileMTime(kIndexFile);
    long age = mtime < 0 ? -1 : (long)(time(nullptr) - mtime);
    bool fresh = cachedUrl == url && age >= 0 && age < kIndexTtl;
    bool haveCache = cachedUrl == url && ReadWholeFile(kIndexFile, body);
    if (!fresh)
    {
        std::string fetched;
        long code = 0;
        HttpOptions o;
        o.timeoutSec = 30;
        o.maxBytes = kIndexMaxBytes;
        if (HttpFetch(url, fetched, o, &code))
        {
            std::map<std::string, FilterMeta> probe;
            if (ParseFilterIndex(fetched, lang, probe))
            {
                MkdirP(FPKGI_DIR "meta/");
                WriteWholeFile(kIndexFile, fetched);
                WriteWholeFile(kIndexUrlFile, url);
                body.swap(fetched);
                haveCache = true;
                LogFmt(LOG_INFO, "Filter index: %s downloaded (%zu bytes, %zu titles).", url.c_str(), body.size(), probe.size());
            }
            else
                LogFmt(LOG_WARN, "Filter index: %s is not a valid index; %s.", url.c_str(), haveCache ? "keeping the cached one" : "none");
        }
        else
            LogFmt(LOG_WARN, "Filter index: %s failed (HTTP %ld); %s.", url.c_str(), code, haveCache ? "using the cached one" : "none");
    }
    std::shared_ptr<std::map<std::string, FilterMeta>> index = std::make_shared<std::map<std::string, FilterMeta>>();
    if (haveCache && !ParseFilterIndex(body, lang, *index))
        index->clear();
    if (fresh)
        LogFmt(LOG_INFO, "Filter index: cached copy (%ld s old, %zu titles).", age, index->size());
    std::lock_guard<std::mutex> lock(s_lock);
    s_index = index;
    s_generation++;
}
} // namespace

void FilterDataStart()
{
    std::string base = g_config.metadataUrl, lang = I18nCurrent();
    {
        std::lock_guard<std::mutex> lock(s_lock);
        if (!s_localLoaded)
            LoadLocalLocked();
        if (s_started && s_startedUrl == base && s_startedLang == lang)
            return;
        s_started = true;
        s_startedUrl = base;
        s_startedLang = lang;
        if (base.empty())
        {
            if (s_index)
                s_generation++;
            s_index.reset();
            return;
        }
    }
    if (!StartThread("filter index", [base, lang]() { IndexWorker(base, lang); }, 1024 * 1024 * 2))
        LogFmt(LOG_WARN, "Filter index: thread didn't start.");
}

unsigned FilterDataGeneration() { return s_generation.load(); }

FilterMeta FilterDataFor(const std::string &titleId, const Item *base)
{
    FilterMeta f;
    if (base && base->meta)
        f = FilterMetaFrom(MetaFromJson(*base->meta, I18nCurrent()));
    std::lock_guard<std::mutex> lock(s_lock);
    if (s_index)
    {
        auto it = s_index->find(titleId);
        if (it != s_index->end())
            FilterMetaMerge(f, it->second);
    }
    if (!s_localLoaded)
        LoadLocalLocked();
    auto it = s_local.find(titleId);
    if (it != s_local.end())
        FilterMetaMerge(f, it->second);
    return f;
}

void FilterRemember(const std::string &titleId, const GameMeta &merged)
{
    FilterMeta m = FilterMetaFrom(merged);
    if (titleId.empty() || m.Empty() || titleId.find_first_of("\t\n\r") != std::string::npos)
        return;
    std::string text, line = FilterMetaLine(titleId, m);
    {
        std::lock_guard<std::mutex> lock(s_lock);
        if (!s_localLoaded)
            LoadLocalLocked();
        auto it = s_local.find(titleId);
        if (it != s_local.end() && FilterMetaLine(titleId, it->second) == line)
            return;
        s_local[titleId] = m;
        for (auto &e : s_local)
            text += FilterMetaLine(e.first, e.second) + "\n";
        s_generation++;
    }
    MkdirP(FPKGI_DIR "meta/");
    WriteWholeFile(kLocalFile, text);
}
#endif
