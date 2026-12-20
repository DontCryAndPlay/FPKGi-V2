#include "metadata.hpp"

#ifndef METADATA_PURE
#include "content.hpp"
#include "filters.hpp"
#include "http.hpp"
#include "i18n.hpp"
#include "install_paths.hpp"
#include "log.hpp"
#include "threads.hpp"
#include "util.hpp"

#include <map>
#include <atomic>
#include <mutex>
#include <unordered_map>
#endif

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

namespace
{
const size_t kMaxDescription = 3000; // bytes shown at most (store texts reach ~4 KB)
const int kMaxGenres = 4;
const int kMaxDescriptors = 6;
const int kMaxFeatures = 8;
const int kMaxScreenshots = 4;

std::string Lower(std::string s)
{
    for (char &c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

std::string TrimSpace(const std::string &s)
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
    return TrimSpace(v->s);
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
    else if (cp < 0x110000)
    {
        out += (char)(0xF0 | (cp >> 18));
        out += (char)(0x80 | ((cp >> 12) & 0x3F));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    }
}

void AddUnique(std::vector<std::string> &list, const std::string &text, int cap)
{
    std::string t = TrimSpace(text);
    if (t.empty() || (int)list.size() >= cap)
        return;
    for (auto &have : list)
        if (Lower(have) == Lower(t))
            return;
    list.push_back(t);
}

void AddGenre(std::vector<std::string> &genres, const std::string &g) { AddUnique(genres, g, kMaxGenres); }

// A list field: array of strings, or "A, B" text.
void ListFrom(const JValue *v, std::vector<std::string> &out, int cap)
{
    if (v && v->IsArray())
    {
        for (auto &e : v->items)
            AddUnique(out, e.IsObject() ? StrOf(e.Get("value")) : StrOf(&e), cap);
        return;
    }
    std::string list = StrOf(v);
    size_t start = 0;
    while (start <= list.size())
    {
        size_t comma = list.find(',', start);
        AddUnique(out, list.substr(start, comma == std::string::npos ? std::string::npos : comma - start), cap);
        if (comma == std::string::npos)
            break;
        start = comma + 1;
    }
}

void JsonList(JValue &o, const char *key, const std::vector<std::string> &list)
{
    if (list.empty())
        return;
    JValue a = JValue::MakeArray();
    for (auto &g : list)
        a.items.push_back(JValue::MakeString(g));
    o.Set(key, a);
}

void SetIfEmpty(std::string &into, const std::string &from)
{
    if (into.empty())
        into = from;
}

void SetIfEmpty(std::vector<std::string> &into, const std::vector<std::string> &from)
{
    if (into.empty())
        into = from;
}

// Days since 1970-01-01 of a civil date, and back (Howard Hinnant's algorithms).
long DaysFromCivil(long y, unsigned m, unsigned d)
{
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long)doe - 719468;
}

void CivilFromDays(long z, long &y, unsigned &m, unsigned &d)
{
    z += 719468;
    long era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = (long)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
}

const JValue *FindDescription(const JValue *list, const char *type)
{
    if (!list || !list->IsArray())
        return nullptr;
    for (auto &d : list->items)
        if (d.IsObject() && StrOf(d.Get("type")) == type && !StrOf(d.Get("value")).empty())
            return d.Get("value");
    return nullptr;
}

void GenresFrom(const JValue *list, std::vector<std::string> &genres)
{
    if (!list || !list->IsArray())
        return;
    for (auto &g : list->items)
        AddGenre(genres, g.IsObject() ? StrOf(g.Get("value")) : StrOf(&g));
}
} // namespace

bool GameMeta::Complete() const
{
    return !description.empty() && !genres.empty() && !publisher.empty() && !releaseDate.empty() && !ageRating.empty() &&
           !ageDescriptors.empty() && !starRating.empty() && !players.empty() && !features.empty() && !screenshots.empty();
}

bool GameMeta::Empty() const
{
    return description.empty() && genres.empty() && publisher.empty() && developer.empty() && releaseDate.empty() && ageRating.empty() &&
           ageDescriptors.empty() && starRating.empty() && players.empty() && features.empty() && screenshots.empty();
}

std::string PickLanguageKey(const JValue *v, const std::string &lang)
{
    if (!v || !v->IsObject() || v->items.empty())
        return "";
    if (v->Get(lang.c_str()))
        for (size_t i = 0; i < v->keys.size(); i++)
            if (Lower(v->keys[i]) == Lower(lang))
                return v->keys[i];
    // pt-PT and pt-BR fall back to "pt" (the metadata DB's Portuguese), then any other "pt-*".
    std::string base = Lower(lang.substr(0, lang.find('-')));
    for (size_t i = 0; i < v->keys.size(); i++)
        if (Lower(v->keys[i]) == base)
            return v->keys[i];
    for (size_t i = 0; i < v->keys.size(); i++)
        if (Lower(v->keys[i]).compare(0, base.size() + 1, base + "-") == 0)
            return v->keys[i];
    for (size_t i = 0; i < v->keys.size(); i++)
        if (Lower(v->keys[i]) == "en")
            return v->keys[i];
    for (size_t i = 0; i < v->keys.size(); i++)
        if (Lower(v->keys[i]).compare(0, 3, "en-") == 0)
            return v->keys[i];
    return v->keys[0];
}

const JValue *PickLanguage(const JValue *v, const std::string &lang)
{
    if (!v || v->type == JValue::Null)
        return nullptr;
    if (!v->IsObject())
        return v;
    if (v->items.empty())
        return nullptr;
    std::string key = PickLanguageKey(v, lang);
    for (size_t i = 0; i < v->keys.size(); i++)
        if (v->keys[i] == key)
            return &v->items[i];
    return nullptr;
}

GameMeta MetaFromJson(const JValue &obj, const std::string &lang)
{
    GameMeta m;
    if (!obj.IsObject())
        return m;
    m.description = CapText(StripHtml(StrOf(PickLanguage(obj.Get("description"), lang))), kMaxDescription);
    // Credit of that description: "description_source" of the same language key (DB files), or a plain object
    // (a cached part, already one language).
    if (!m.description.empty())
        if (const JValue *ds = obj.Get("description_source"))
        {
            const JValue *src = nullptr;
            if (ds->IsObject() && (ds->Get("source") || ds->Get("license")))
                src = ds;
            else if (ds->IsObject())
            {
                std::string key = PickLanguageKey(obj.Get("description"), lang);
                src = key.empty() ? nullptr : ds->Get(key.c_str());
            }
            if (src && src->IsObject())
            {
                m.descriptionSource = StrOf(src->Get("source"));
                m.descriptionLicense = StrOf(src->Get("license"));
                m.descriptionUrl = StrOf(src->Get("url"));
            }
        }
    ListFrom(PickLanguage(obj.Get("genres"), lang), m.genres, kMaxGenres);
    ListFrom(PickLanguage(obj.Get("age_descriptors"), lang), m.ageDescriptors, kMaxDescriptors);
    ListFrom(PickLanguage(obj.Get("features"), lang), m.features, kMaxFeatures);
    m.players = StrOf(PickLanguage(obj.Get("players"), lang));
    // "screenshots" and the optional "screenshots_large" (same order, for the full-screen viewer) stay paired.
    {
        auto isUrl = [](const std::string &u) { return u.compare(0, 8, "https://") == 0 || u.compare(0, 7, "http://") == 0; };
        const JValue *shots = PickLanguage(obj.Get("screenshots"), lang), *large = PickLanguage(obj.Get("screenshots_large"), lang);
        std::vector<std::string> small;
        if (shots && shots->IsArray())
            for (size_t i = 0; i < shots->items.size() && (int)m.screenshots.size() < kMaxScreenshots; i++)
            {
                std::string u = StrOf(&shots->items[i]);
                if (!isUrl(u))
                    continue;
                std::string big = large && large->IsArray() && i < large->items.size() ? StrOf(&large->items[i]) : "";
                m.screenshots.push_back(u);
                m.screenshotsLarge.push_back(isUrl(big) ? big : "");
            }
        else
        {
            ListFrom(shots, small, kMaxScreenshots); // "a, b" text
            for (auto &u : small)
                if (isUrl(u))
                {
                    m.screenshots.push_back(u);
                    m.screenshotsLarge.push_back("");
                }
        }
    }
    if (const JValue *videos = obj.Get("videos"))
        if (videos->IsArray())
            for (auto &v : videos->items)
            {
                VideoInfo vi;
                vi.url = StrOf(v.IsObject() ? v.Get("url") : &v);
                if ((vi.url.compare(0, 8, "https://") != 0 && vi.url.compare(0, 7, "http://") != 0) || m.videos.size() >= 4)
                    continue;
                if (v.IsObject())
                {
                    vi.width = atoi(StrOf(v.Get("width")).c_str());
                    vi.height = atoi(StrOf(v.Get("height")).c_str());
                    vi.duration = atof(StrOf(v.Get("duration")).c_str());
                    vi.size = strtoull(StrOf(v.Get("size")).c_str(), nullptr, 10);
                }
                m.videos.push_back(vi);
            }
    double stars = atof(StrOf(obj.Get("star_rating")).c_str());
    if (stars > 0 && stars <= 5)
    {
        char buf[16];
        snprintf(buf, sizeof(buf), "%.2f", stars);
        m.starRating = buf;
        long count = atol(StrOf(obj.Get("rating_count")).c_str());
        if (count > 0)
            m.ratingCount = std::to_string(count);
    }
    m.publisher = StrOf(PickLanguage(obj.Get("publisher"), lang));
    m.developer = StrOf(PickLanguage(obj.Get("developer"), lang));
    m.releaseDate = StrOf(obj.Get("release_date"));
    if (m.releaseDate.size() > 10 && m.releaseDate[4] == '-' && m.releaseDate[10] == 'T')
        m.releaseDate = StoreReleaseDate(m.releaseDate);
    m.ageRating = StrOf(PickLanguage(obj.Get("age_rating"), lang));
    return m;
}

JValue MetaToJson(const GameMeta &m)
{
    JValue o = JValue::MakeObject();
    if (!m.description.empty())
        o.Set("description", JValue::MakeString(m.description));
    if (!m.description.empty() && (!m.descriptionSource.empty() || !m.descriptionLicense.empty()))
    {
        JValue src = JValue::MakeObject();
        src.Set("source", JValue::MakeString(m.descriptionSource));
        src.Set("license", JValue::MakeString(m.descriptionLicense));
        if (!m.descriptionUrl.empty())
            src.Set("url", JValue::MakeString(m.descriptionUrl));
        o.Set("description_source", src);
    }
    JsonList(o, "genres", m.genres);
    if (!m.publisher.empty())
        o.Set("publisher", JValue::MakeString(m.publisher));
    if (!m.developer.empty())
        o.Set("developer", JValue::MakeString(m.developer));
    if (!m.releaseDate.empty())
        o.Set("release_date", JValue::MakeString(m.releaseDate));
    if (!m.ageRating.empty())
        o.Set("age_rating", JValue::MakeString(m.ageRating));
    JsonList(o, "age_descriptors", m.ageDescriptors);
    if (!m.starRating.empty())
    {
        JValue n;
        n.type = JValue::Number;
        n.s = m.starRating;
        o.Set("star_rating", n);
        if (!m.ratingCount.empty())
        {
            n.s = m.ratingCount;
            o.Set("rating_count", n);
        }
    }
    if (!m.players.empty())
        o.Set("players", JValue::MakeString(m.players));
    JsonList(o, "features", m.features);
    JsonList(o, "screenshots", m.screenshots);
    if (!m.videos.empty())
    {
        JValue a = JValue::MakeArray();
        for (auto &v : m.videos)
        {
            JValue o2 = JValue::MakeObject();
            o2.Set("url", JValue::MakeString(v.url));
            JValue n;
            n.type = JValue::Number;
            n.s = std::to_string(v.width);
            o2.Set("width", n);
            n.s = std::to_string(v.height);
            o2.Set("height", n);
            char d[32];
            snprintf(d, sizeof(d), "%.3f", v.duration);
            n.s = d;
            o2.Set("duration", n);
            n.s = std::to_string((unsigned long long)v.size);
            o2.Set("size", n);
            a.items.push_back(o2);
        }
        o.Set("videos", a);
    }
    bool anyLarge = false;
    for (auto &u : m.screenshotsLarge)
        anyLarge |= !u.empty();
    if (anyLarge)
    {
        JValue a = JValue::MakeArray();
        for (auto &u : m.screenshotsLarge)
            a.items.push_back(JValue::MakeString(u));
        o.Set("screenshots_large", a);
    }
    return o;
}

void MetaMerge(GameMeta &into, const GameMeta &from)
{
    if (into.description.empty() && !from.description.empty())
    {
        // The credit travels with its text.
        into.description = from.description;
        into.descriptionSource = from.descriptionSource;
        into.descriptionLicense = from.descriptionLicense;
        into.descriptionUrl = from.descriptionUrl;
    }
    SetIfEmpty(into.genres, from.genres);
    SetIfEmpty(into.publisher, from.publisher);
    SetIfEmpty(into.developer, from.developer);
    SetIfEmpty(into.releaseDate, from.releaseDate);
    SetIfEmpty(into.ageRating, from.ageRating);
    SetIfEmpty(into.ageDescriptors, from.ageDescriptors);
    if (into.starRating.empty())
    {
        into.starRating = from.starRating;
        into.ratingCount = from.ratingCount;
    }
    SetIfEmpty(into.players, from.players);
    SetIfEmpty(into.features, from.features);
    if (into.videos.empty())
        into.videos = from.videos;
    if (into.screenshots.empty())
    {
        into.screenshots = from.screenshots;
        into.screenshotsLarge = from.screenshotsLarge;
    }
}

bool ParseStoreProduct(const std::string &body, GameMeta &out, bool *notFound)
{
    if (notFound)
        *notFound = false;
    JValue doc;
    if (!JsonParse(body.data(), body.size(), doc, nullptr) || !doc.IsObject())
        return false;
    const JValue *data = doc.Get("data");
    const JValue *p = data ? data->Get("productRetrieve") : nullptr;
    if (!p || !p->IsObject())
    {
        // A GraphQL answer without the product (not sold in that store, "no required storefront").
        if (notFound)
            *notFound = data != nullptr || doc.Get("errors") != nullptr;
        return false;
    }
    const JValue *c = p->Get("concept");
    if (c && !c->IsObject())
        c = nullptr;

    const JValue *desc = FindDescription(p->Get("descriptions"), "LONG");
    if (!desc && c)
        desc = FindDescription(c->Get("descriptions"), "LONG");
    if (!desc)
        desc = FindDescription(p->Get("descriptions"), "SHORT");
    if (!desc && c)
        desc = FindDescription(c->Get("descriptions"), "SHORT");
    GameMeta m;
    m.description = CapText(StripHtml(StrOf(desc)), kMaxDescription);
    GenresFrom(p->Get("combinedLocalizedGenres"), m.genres);
    if (m.genres.empty() && c)
        GenresFrom(c->Get("combinedLocalizedGenres"), m.genres);
    m.publisher = StrOf(p->Get("publisherName"));
    if (m.publisher.empty() && c)
        m.publisher = StrOf(c->Get("publisherName"));
    std::string release = StrOf(p->Get("releaseDate"));
    if (release.empty() && c)
        if (const JValue *r = c->Get("releaseDate"))
            release = r->IsObject() ? StrOf(r->Get("value")) : StrOf(r);
    m.releaseDate = StoreReleaseDate(release);
    if (const JValue *rating = p->Get("contentRating"))
        if (rating->IsObject())
        {
            m.ageRating = StrOf(rating->Get("description"));
            for (const char *key : {"descriptors", "interactiveElements"})
            {
                const JValue *list = rating->Get(key);
                if (list && list->IsArray())
                    for (auto &e : list->items)
                        if (e.IsObject())
                            AddUnique(m.ageDescriptors, StrOf(e.Get("description")), kMaxDescriptors);
            }
        }
    // Players and features: the count from the notices, the store's own localized lines for the rest
    // ("Online play optional", "PS4 Pro Enhanced", "PS VR required"...).
    for (const JValue *owner : {p, c})
    {
        if (!owner)
            continue;
        const JValue *notices = owner->Get("compatibilityNotices");
        if (m.players.empty() && notices && notices->IsArray())
            for (auto &n : notices->items)
                if (n.IsObject() && StrOf(n.Get("type")) == "NO_OF_PLAYERS")
                    m.players = StrOf(n.Get("value"));
        if (m.features.empty())
        {
            std::string lines = StripHtml(StrOf(FindDescription(owner->Get("descriptions"), "COMPATIBILITY_NOTICE")));
            size_t start = 0;
            while (start < lines.size())
            {
                size_t nl = lines.find('\n', start);
                AddUnique(m.features, lines.substr(start, nl == std::string::npos ? std::string::npos : nl - start), kMaxFeatures);
                if (nl == std::string::npos)
                    break;
                start = nl + 1;
            }
        }
    }
    // Screenshots, asked small from the image server (?w=480: ~35 KB instead of ~1 MB).
    for (const JValue *owner : {p, c})
    {
        const JValue *media = owner ? owner->Get("media") : nullptr;
        if (!m.screenshots.empty() || !media || !media->IsArray())
            continue;
        for (auto &e : media->items)
            if (e.IsObject() && StrOf(e.Get("role")) == "SCREENSHOT" && StrOf(e.Get("type")) == "IMAGE" &&
                (int)m.screenshots.size() < kMaxScreenshots)
            {
                std::string url = StrOf(e.Get("url"));
                if (url.compare(0, 8, "https://") == 0 && url.find('?') == std::string::npos)
                {
                    m.screenshots.push_back(url + "?w=480");
                    m.screenshotsLarge.push_back(url + "?w=1280");
                }
            }
    }
    out = m;
    return true;
}

bool ParseStoreStarRating(const std::string &body, GameMeta &out)
{
    JValue doc;
    if (!JsonParse(body.data(), body.size(), doc, nullptr) || !doc.IsObject())
        return false;
    const JValue *data = doc.Get("data");
    const JValue *p = data ? data->Get("productRetrieve") : nullptr;
    const JValue *r = p && p->IsObject() ? p->Get("starRating") : nullptr;
    if (!r || !r->IsObject())
        return false;
    double stars = atof(StrOf(r->Get("averageRating")).c_str());
    long count = atol(StrOf(r->Get("totalRatingsCount")).c_str());
    if (stars <= 0 || stars > 5 || count <= 0)
        return false;
    char buf[16];
    snprintf(buf, sizeof(buf), "%.2f", stars);
    out.starRating = buf;
    out.ratingCount = std::to_string(count);
    return true;
}

std::string StripHtml(const std::string &html)
{
    std::string text;
    size_t i = 0;
    while (i < html.size())
    {
        char ch = html[i];
        if (ch == '<')
        {
            size_t end = html.find('>', i);
            if (end == std::string::npos)
                break;
            std::string tag = Lower(html.substr(i + 1, end - i - 1));
            size_t nameEnd = tag.find_first_of(" /\t\r\n", tag[0] == '/' ? 1 : 0);
            std::string name = tag.substr(0, nameEnd);
            if (name == "br" || name == "/p" || name == "p" || name == "/ul" || name == "/div" || name == "div" ||
                name == "/h1" || name == "/h2" || name == "/h3")
                text += '\n';
            else if (name == "li")
                text += "\n\xE2\x80\xA2 ";
            i = end + 1;
            continue;
        }
        if (ch == '&')
        {
            size_t semi = html.find(';', i);
            if (semi != std::string::npos && semi - i <= 10)
            {
                std::string ent = html.substr(i + 1, semi - i - 1);
                unsigned cp = 0;
                if (ent == "amp")
                    cp = '&';
                else if (ent == "lt")
                    cp = '<';
                else if (ent == "gt")
                    cp = '>';
                else if (ent == "quot")
                    cp = '"';
                else if (ent == "apos")
                    cp = '\'';
                else if (ent == "nbsp")
                    cp = ' ';
                else if (ent.size() > 1 && ent[0] == '#')
                    cp = (unsigned)strtoul(ent.c_str() + (ent[1] == 'x' || ent[1] == 'X' ? 2 : 1), nullptr,
                                           ent[1] == 'x' || ent[1] == 'X' ? 16 : 10);
                if (cp)
                {
                    AppendUtf8(text, cp);
                    i = semi + 1;
                    continue;
                }
            }
        }
        text += ch == '\r' || ch == '\t' ? ' ' : ch;
        i++;
    }
    // Lines trimmed, runs of spaces folded, at most one empty line between paragraphs.
    std::string out, line;
    int blank = 0;
    size_t start = 0;
    while (start <= text.size())
    {
        size_t nl = text.find('\n', start);
        std::string raw = text.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        line.clear();
        for (char c : raw)
            if (c != ' ' || (!line.empty() && line.back() != ' '))
                line += c;
        line = TrimSpace(line);
        if (line.empty())
            blank++;
        else
        {
            if (!out.empty())
                out += blank ? "\n\n" : "\n";
            out += line;
            blank = 0;
        }
        if (nl == std::string::npos)
            break;
        start = nl + 1;
    }
    return out;
}

std::string CapText(const std::string &text, size_t maxBytes)
{
    if (text.size() <= maxBytes)
        return text;
    size_t cut = maxBytes;
    while (cut > 0 && ((unsigned char)text[cut] & 0xC0) == 0x80)
        cut--;
    size_t space = text.find_last_of(" \n", cut);
    if (space != std::string::npos && space > maxBytes * 3 / 4)
        cut = space;
    return TrimSpace(text.substr(0, cut)) + "\xE2\x80\xA6";
}

std::string StoreReleaseDate(const std::string &iso)
{
    int y = 0, mo = 0, d = 0, h = 0;
    if (sscanf(iso.c_str(), "%4d-%2d-%2d", &y, &mo, &d) != 3 || mo < 1 || mo > 12 || d < 1 || d > 31)
        return "";
    // Dates come as local midnight in UTC ("2016-11-17T23:00:00Z" for Nov 18 in Europe): round to the day.
    if (iso.size() >= 13 && iso[10] == 'T')
        h = atoi(iso.c_str() + 11);
    long days = DaysFromCivil(y, (unsigned)mo, (unsigned)d) + (h >= 12 ? 1 : 0);
    long yy;
    unsigned mm, dd;
    CivilFromDays(days, yy, mm, dd);
    char buf[40];
    snprintf(buf, sizeof(buf), "%04ld-%02u-%02u", yy, mm, dd);
    return buf;
}

std::vector<std::string> StoreLocales(const std::string &contentId, const std::string &lang)
{
    struct Map
    {
        const char *lang, *locale;
    };
    // Store fronts that sell each region's content in the UI language.
    static const Map kEurope[] = {{"en", "en-gb"}, {"es", "es-es"}, {"fr", "fr-fr"}, {"de", "de-de"}, {"it", "it-it"},
                                  {"pt-PT", "pt-pt"}, {"pt-BR", "pt-pt"}, {"ru", "ru-ru"}, {"pl", "pl-pl"}, {"nl", "nl-nl"},
                                  {"tr", "tr-tr"}};
    static const Map kAmerica[] = {{"en", "en-us"}, {"es", "es-mx"}, {"fr", "fr-ca"}, {"pt-BR", "pt-br"}, {"pt-PT", "pt-br"}};
    static const Map kAsia[] = {{"en", "en-hk"}, {"zh-Hant", "zh-hant-hk"}, {"zh-Hans", "zh-hans-hk"}, {"ko", "ko-kr"}};
    static const Map kJapan[] = {{"ja", "ja-jp"}};
    const Map *maps = nullptr;
    size_t count = 0;
    std::vector<std::string> fallback;
    char region = contentId.empty() ? 'U' : contentId[0];
    switch (region)
    {
    case 'E': maps = kEurope; count = sizeof(kEurope) / sizeof(kEurope[0]); fallback = {"en-gb", "en-se"}; break;
    case 'J': maps = kJapan; count = 1; fallback = {"ja-jp"}; break;
    case 'H': maps = kAsia; count = sizeof(kAsia) / sizeof(kAsia[0]); fallback = {"en-hk", "en-sg"}; break;
    default: maps = kAmerica; count = sizeof(kAmerica) / sizeof(kAmerica[0]); fallback = {"en-us", "en-ca"}; break;
    }
    std::vector<std::string> out;
    for (size_t i = 0; i < count; i++)
        if (lang == maps[i].lang)
            out.push_back(maps[i].locale);
    for (auto &f : fallback)
        if (out.empty() || out[0] != f)
            out.push_back(f);
    return out;
}

bool IsContentId(const std::string &s)
{
    // XXYYYY-XXXXYYYYY_ZZ-LABEL (36 characters): region, publisher, title id, version, label.
    if (s.size() != 36 || s[6] != '-' || s[16] != '_' || s[19] != '-')
        return false;
    for (size_t i = 0; i < s.size(); i++)
    {
        char c = s[i];
        if (i == 6 || i == 16 || i == 19)
            continue;
        bool upper = c >= 'A' && c <= 'Z', digit = c >= '0' && c <= '9';
        if ((i < 2 || (i >= 7 && i < 11)) ? !upper : !(upper || digit))
            return false;
    }
    return true;
}

std::string ContentIdIn(const std::string &text)
{
    for (size_t i = 0; i + 36 <= text.size(); i++)
        if (text[i + 6] == '-' && text[i + 16] == '_' && text[i + 19] == '-')
        {
            std::string id = text.substr(i, 36);
            // A URL escape right before the id ("%5B" = '[' in portal links) is a boundary too.
            bool escaped = i >= 3 && text[i - 3] == '%' && isxdigit((unsigned char)text[i - 2]) &&
                           isxdigit((unsigned char)text[i - 1]);
            bool edgeOk = (i == 0 || escaped || !isalnum((unsigned char)text[i - 1])) &&
                          (i + 36 == text.size() || !isalnum((unsigned char)text[i + 36]));
            if (edgeOk && IsContentId(id))
                return id;
        }
    return "";
}

bool ContentIdLabelZero(const std::string &contentId)
{
    return IsContentId(contentId) && contentId.compare(contentId.size() - 16, 16, "0000000000000000") == 0;
}

std::string PkgHeaderContentId(const std::string &head)
{
    if (head.size() < 0x40 + 0x24 || memcmp(head.data(), "\x7F" "CNT", 4) != 0)
        return "";
    std::string id = head.substr(0x40, 0x24);
    return IsContentId(id) ? id : "";
}

std::string StoreQueryUrl(const std::string &contentId, bool starRating)
{
    // Persisted queries of the store's web site (whitelisted: only these exact hashes are accepted); public,
    // no login. %7B = {, %22 = ", %3A = :, %2C = ,, %7D = }.
    return std::string("https://web.np.playstation.com/api/graphql/v1/op?operationName=") +
           (starRating ? "wcaProductStarRatingRetrive" : "metGetProductById") +
           "&variables=%7B%22productId%22%3A%22" + contentId + "%22%7D"
           "&extensions=%7B%22persistedQuery%22%3A%7B%22version%22%3A1%2C%22sha256Hash%22%3A%22" +
           (starRating ? "799fa113378f699281e0eda3154c54e03d763f6a98ad9a1378d58b1c2cb76cec"
                       : "a128042177bd93dd831164103d53b73ef790d56f51dae647064cb8f9d9fc9d1a") +
           "%22%7D%7D";
}

namespace
{
// ESRB's code inside the store's text ("ESRB Mature", "ESRB M", "Everyone 10+"): "E", "E10+", "T", "M", "AO", "RP".
std::string EsrbCode(const std::string &lower)
{
    std::string rest = TrimSpace(lower.compare(0, 4, "esrb") == 0 ? lower.substr(4) : lower);
    if (rest.find("pending") != std::string::npos || rest == "rp")
        return "RP";
    if (rest.find("adults only") != std::string::npos || rest == "ao")
        return "AO";
    if (rest.find("mature") != std::string::npos || rest == "m")
        return "M";
    if (rest.find("everyone 10") != std::string::npos || rest == "e10+" || rest == "e10")
        return "E10+";
    if (rest.find("teen") != std::string::npos || rest == "t")
        return "T";
    if (rest.find("everyone") != std::string::npos || rest == "e")
        return "E";
    return "";
}
} // namespace

int AgeRatingTone(const std::string &rating)
{
    std::string lower = Lower(TrimSpace(rating));
    if (lower.empty())
        return 0;
    if (lower.compare(0, 4, "esrb") == 0)
    {
        std::string code = EsrbCode(lower);
        return code == "E" || code == "E10+" ? 1 : code == "T" ? 2 : code == "M" || code == "AO" ? 3 : 0;
    }
    if (lower.compare(0, 4, "cero") == 0)
    {
        std::string rest = TrimSpace(lower.substr(4));
        return rest == "a" ? 1 : rest == "b" || rest == "c" ? 2 : rest == "d" || rest == "z" ? 3 : 0;
    }
    // PEGI 3/7/12/16/18 and the other age-number systems (USK, GRAC, BBFC...): the first number in the text.
    size_t i = 0;
    while (i < lower.size() && !(lower[i] >= '0' && lower[i] <= '9'))
        i++;
    if (i == lower.size())
        return 0;
    int n = 0;
    for (; i < lower.size() && lower[i] >= '0' && lower[i] <= '9' && n < 1000; i++)
        n = n * 10 + (lower[i] - '0');
    return n >= 17 ? 3 : n >= 12 ? 2 : 1;
}

std::string AgeRatingShort(const std::string &rating)
{
    std::string lower = Lower(TrimSpace(rating));
    if (lower.compare(0, 4, "esrb") == 0)
    {
        std::string code = EsrbCode(lower);
        if (!code.empty())
            return "ESRB " + code;
    }
    return TrimSpace(rating);
}

#ifndef METADATA_PURE
// ---- fetch, cache, UI-thread state ----
namespace
{
const char *kMetaDir = FPKGI_DIR "meta/";
const long kTtlFound = 30L * 24 * 3600;
const long kTtlMissing = 24L * 3600;
// 2: + star rating, age descriptors, players, features, screenshots; 3: + developer, description_source (the DB's
// Wikipedia texts must keep their credit: older caches are fetched again).
const char *kCacheVersion = "3";

struct Request
{
    std::string key; // TITLE_ID.lang
    std::string titleId, lang, url, contentId, dbBase;
    int kind = KIND_GAMES;
    bool store = false;
};

struct Remote
{
    GameMeta db, store;
    bool done = false;
    bool storeAsked = false; // asked with the store on (else asked again once it is switched on)
    std::string dbBase;
};

std::mutex s_lock;
// After one failure to reach the store (no HTTP answer at all) no more store lookups this session: every page
// would wait for the same timeout again.
std::atomic<bool> s_storeUnreachable(false);
std::unordered_map<std::string, Remote> s_remote; // by key; done=false while it is fetched
std::vector<Request> s_queue;                     // newest last; at most a few
bool s_running = false;
unsigned s_generation = 0;

std::string CachePath(const std::string &key) { return std::string(kMetaDir) + key + ".json"; }

// Age ratings seen by fetched/cached pages, so list rows can show a badge without reading a cache file each:
// one small file, "TITLE_ID<TAB>PEGI 18" per line, loaded when the first row asks.
const char *kAgeIndex = FPKGI_DIR "meta/ages.txt";
std::map<std::string, std::string> s_ages;
bool s_agesLoaded = false;

void LoadAgesLocked()
{
    s_agesLoaded = true;
    std::string text;
    if (!ReadWholeFile(kAgeIndex, text))
        return;
    size_t start = 0;
    while (start < text.size())
    {
        size_t nl = text.find('\n', start);
        std::string line = text.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        size_t tab = line.find('\t');
        if (tab != std::string::npos && tab > 0 && tab + 1 < line.size() && s_ages.size() < 20000)
            s_ages[line.substr(0, tab)] = line.substr(tab + 1);
        if (nl == std::string::npos)
            break;
        start = nl + 1;
    }
}

void RememberAge(const std::string &titleId, const std::string &rating)
{
    if (titleId.empty() || rating.empty() || rating.find_first_of("\t\n\r") != std::string::npos)
        return;
    std::string text;
    {
        std::lock_guard<std::mutex> lock(s_lock);
        if (!s_agesLoaded)
            LoadAgesLocked();
        auto it = s_ages.find(titleId);
        if (it != s_ages.end() && it->second == rating)
            return;
        s_ages[titleId] = rating;
        for (auto &e : s_ages)
            text += e.first + "\t" + e.second + "\n";
    }
    MkdirP(kMetaDir);
    WriteWholeFile(kAgeIndex, text);
}

// The cache is valid for this request: fresh, same DB URL, and the store asked when it is on now.
bool LoadCache(const Request &r, Remote &out)
{
    std::string text;
    if (!ReadWholeFile(CachePath(r.key), text))
        return false;
    JValue doc;
    if (!JsonParse(text.data(), text.size(), doc, nullptr) || !doc.IsObject())
        return false;
    if (StrOf(doc.Get("version")) != kCacheVersion)
        return false;
    long fetched = atol(StrOf(doc.Get("fetched")).c_str());
    const JValue *db = doc.Get("db"), *store = doc.Get("ps_store");
    bool found = (db && db->IsObject()) || (store && store->IsObject());
    long age = (long)time(nullptr) - fetched;
    if (age < 0 || age > (found ? kTtlFound : kTtlMissing))
        return false;
    if (StrOf(doc.Get("db_url")) != r.dbBase)
        return false;
    const JValue *asked = doc.Get("store_asked");
    if (r.store && !(asked && asked->AsBool(false)))
        return false;
    if (db && db->IsObject())
        out.db = MetaFromJson(*db, r.lang);
    if (store && store->IsObject())
        out.store = MetaFromJson(*store, r.lang);
    return true;
}

void SaveCache(const Request &r, const Remote &m, bool dbFound, bool storeFound, const std::string &contentId)
{
    JValue doc = JValue::MakeObject();
    char now[32];
    snprintf(now, sizeof(now), "%ld", (long)time(nullptr));
    JValue fetched;
    fetched.type = JValue::Number;
    fetched.s = now;
    doc.Set("fetched", fetched);
    fetched.s = kCacheVersion;
    doc.Set("version", fetched);
    doc.Set("title_id", JValue::MakeString(r.titleId));
    doc.Set("lang", JValue::MakeString(r.lang));
    doc.Set("content_id", JValue::MakeString(contentId));
    doc.Set("db_url", JValue::MakeString(r.dbBase));
    doc.Set("store_asked", JValue::MakeBool(r.store));
    doc.Set("db", dbFound ? MetaToJson(m.db) : JValue::MakeNull());
    doc.Set("ps_store", storeFound ? MetaToJson(m.store) : JValue::MakeNull());
    MkdirP(kMetaDir);
    if (!WriteWholeFile(CachePath(r.key), JsonWrite(doc, true)))
        LogFmt(LOG_WARN, "Metadata: couldn't write %s", CachePath(r.key).c_str());
}

// 1 = found, 0 = the server said there is none, -1 = network trouble (not cached).
int FetchDb(const Request &r, GameMeta &out, std::string &contentId)
{
    std::string base = r.dbBase;
    while (!base.empty() && base.back() == '/')
        base.pop_back();
    std::string url = base + "/" + r.titleId + ".json", body;
    long code = 0;
    HttpOptions o;
    o.timeoutSec = 15;
    o.maxBytes = 256 * 1024;
    if (!HttpFetch(url, body, o, &code))
        return code == 404 || code == 410 ? 0 : -1;
    JValue doc;
    if (!JsonParse(body.data(), body.size(), doc, nullptr) || !doc.IsObject())
    {
        LogFmt(LOG_WARN, "Metadata DB: %s is not valid JSON.", url.c_str());
        return 0;
    }
    out = MetaFromJson(doc, r.lang);
    std::string cid = ToUpper(StrOf(doc.Get("content_id")));
    if (IsContentId(cid))
        contentId = cid;
    LogFmt(LOG_INFO, "Metadata DB: %s ok.", url.c_str());
    return out.Empty() ? 0 : 1;
}

// Content id without a catalog field: the installed package, then the package URL, then the first bytes
// of the package itself (one small Range request).
std::string FindContentId(const Request &r)
{
    for (auto &path : InstalledPkgPaths(KIND_GAMES, r.titleId, ""))
    {
        FILE *f = fopen(path.c_str(), "rb");
        if (!f)
            continue;
        char head[0x64];
        size_t n = fread(head, 1, sizeof(head), f);
        fclose(f);
        std::string id = PkgHeaderContentId(std::string(head, n));
        if (!id.empty())
            return id;
    }
    std::string id = ContentIdIn(r.url);
    if (!id.empty())
        return id;
    if (!StartsWith(r.url, "http://") && !StartsWith(r.url, "https://"))
        return "";
    std::string head;
    HttpOptions o;
    o.timeoutSec = 15;
    o.maxBytes = 64 * 1024; // a server that ignores Range is cut off here
    o.keepErrorBody = true;
    o.headers.push_back("Range: bytes=0-127");
    long code = 0;
    HttpFetch(r.url, head, o, &code);
    id = PkgHeaderContentId(head);
    LogFmt(LOG_INFO, "Metadata: package header of %s: HTTP %ld, content id %s", r.titleId.c_str(), code,
           id.empty() ? "not found" : id.c_str());
    return id;
}

int FetchStore(const Request &r, const std::string &contentId, GameMeta &out)
{
    for (auto &locale : StoreLocales(contentId, r.lang))
    {
        std::string body;
        long code = 0;
        HttpOptions o;
        o.timeoutSec = 15;
        o.maxBytes = 512 * 1024;
        o.keepErrorBody = true;
        o.userAgent = "Mozilla/5.0";
        o.headers.push_back("content-type: application/json"); // without it the API refuses GET (CSRF guard)
        o.headers.push_back("x-psn-store-locale-override: " + locale);
        if (!HttpFetch(StoreQueryUrl(contentId), body, o, &code) && code == 0)
        {
            if (!s_storeUnreachable.exchange(true))
                LogFmt(LOG_WARN, "PS Store: no answer for %s (%s): no more store lookups this session.", contentId.c_str(),
                       locale.c_str());
            return -1;
        }
        bool notFound = false;
        if (ParseStoreProduct(body, out, &notFound))
        {
            std::string stars;
            HttpFetch(StoreQueryUrl(contentId, true), stars, o, &code);
            bool rated = ParseStoreStarRating(stars, out);
            LogFmt(LOG_INFO, "PS Store: %s found in %s (star rating %s).", contentId.c_str(), locale.c_str(),
                   rated ? out.starRating.c_str() : "none");
            return 1;
        }
        if (!notFound)
        {
            LogFmt(LOG_WARN, "PS Store: unexpected answer for %s (%s), HTTP %ld.", contentId.c_str(), locale.c_str(), code);
            return -1;
        }
        LogFmt(LOG_INFO, "PS Store: %s not sold in %s.", contentId.c_str(), locale.c_str());
    }
    return 0;
}

void Process(const Request &r)
{
    Remote m;
    m.storeAsked = r.store;
    m.dbBase = r.dbBase;
    if (LoadCache(r, m))
    {
        LogFmt(LOG_DEBUG, "Metadata: %s from the cache.", r.key.c_str());
    }
    else
    {
        std::string contentId = r.contentId;
        int db = r.dbBase.empty() ? 0 : FetchDb(r, m.db, contentId);
        int store = 0;
        if (r.store && s_storeUnreachable)
            store = -1; // not cached: asked again next session
        else if (r.store)
        {
            if (contentId.empty())
                contentId = FindContentId(r);
            if (ContentIdLabelZero(contentId))
                LogFmt(LOG_INFO, "PS Store: %s has a placeholder content id (%s), not looked up.", r.titleId.c_str(), contentId.c_str());
            else if (!contentId.empty())
                store = FetchStore(r, contentId, m.store);
        }
        if (db >= 0 && store >= 0)
            SaveCache(r, m, db == 1, store == 1, contentId);
        LogFmt(LOG_INFO, "Metadata: %s db %d, store %d (content id %s).", r.key.c_str(), db, store,
               contentId.empty() ? "unknown" : contentId.c_str());
    }
    m.done = true;
    GameMeta merged = m.db;
    if (r.store)
        MetaMerge(merged, m.store);
    RememberAge(r.titleId, merged.ageRating);
    FilterRemember(r.titleId, merged);
    std::lock_guard<std::mutex> lock(s_lock);
    s_remote[r.key] = m;
    s_generation++;
}

void Worker()
{
    for (;;)
    {
        Request r;
        {
            std::lock_guard<std::mutex> lock(s_lock);
            if (s_queue.empty())
            {
                s_running = false;
                return;
            }
            r = s_queue.back(); // the page open now first
            s_queue.pop_back();
        }
        Process(r);
    }
}

// UI-thread memo of the last merged result, so a frame costs a comparison.
struct Memo
{
    std::string url, lang;
    unsigned generation = ~0u;
    bool storeOn = false, loading = false;
    GameMeta meta;
} s_memo;

std::string KeyFor(const Item &item, const std::string &lang) { return item.titleId + "." + lang; }

bool WantsRemote(const Item &item)
{
    return item.kind != KIND_DLC && item.kind != KIND_THEMES && !item.titleId.empty() &&
           item.titleId.find_first_of("/\\.") == std::string::npos;
}
} // namespace

void MetaOpen(const Item &item)
{
    std::string lang = I18nCurrent();
    if (!WantsRemote(item) || (g_config.metadataUrl.empty() && !g_config.storeMetadata))
        return;
    if (item.meta && MetaFromJson(*item.meta, lang).Complete())
        return;
    Request r;
    r.key = KeyFor(item, lang);
    r.titleId = item.titleId;
    r.lang = lang;
    r.url = item.url;
    r.contentId = IsContentId(item.contentId) ? item.contentId : "";
    r.dbBase = g_config.metadataUrl;
    r.store = g_config.storeMetadata;
    r.kind = item.kind;
    std::lock_guard<std::mutex> lock(s_lock);
    auto it = s_remote.find(r.key);
    if (it != s_remote.end() && (!it->second.done || ((it->second.storeAsked || !r.store) && it->second.dbBase == r.dbBase)))
        return; // being fetched, or done with these settings
    Remote pending;
    pending.storeAsked = r.store;
    pending.dbBase = r.dbBase;
    s_remote[r.key] = pending;
    s_queue.push_back(r);
    if (s_queue.size() > 4)
    {
        s_remote.erase(s_queue.front().key); // dropped: asked again when that page opens again
        s_queue.erase(s_queue.begin());
    }
    if (!s_running)
    {
        s_running = true;
        if (!StartThread("metadata", Worker, 1024 * 1024 * 2))
        {
            s_running = false;
            s_queue.clear();
            s_remote.erase(r.key);
        }
    }
}

const GameMeta &MetaFor(const Item &item, bool *loading)
{
    std::string lang = I18nCurrent();
    unsigned generation;
    {
        std::lock_guard<std::mutex> lock(s_lock);
        generation = s_generation;
    }
    if (s_memo.url != item.url || s_memo.lang != lang || s_memo.generation != generation || s_memo.storeOn != g_config.storeMetadata ||
        s_memo.loading)
    {
        if (s_memo.lang != lang || s_memo.storeOn != g_config.storeMetadata)
            MetaOpen(item); // language or setting changed on the page: fetch for the new one
        GameMeta m;
        if (item.meta)
            m = MetaFromJson(*item.meta, lang);
        bool pending = false;
        if (WantsRemote(item))
        {
            std::lock_guard<std::mutex> lock(s_lock);
            auto it = s_remote.find(KeyFor(item, lang));
            if (it != s_remote.end())
            {
                pending = !it->second.done;
                MetaMerge(m, it->second.db);
                if (g_config.storeMetadata)
                    MetaMerge(m, it->second.store);
            }
        }
        s_memo.url = item.url;
        s_memo.lang = lang;
        s_memo.generation = generation;
        s_memo.storeOn = g_config.storeMetadata;
        s_memo.loading = pending;
        s_memo.meta = m;
    }
    if (loading)
        *loading = s_memo.loading;
    return s_memo.meta;
}

std::string MetaAgeRating(const Item &item)
{
    if (item.meta)
        if (const JValue *v = item.meta->Get("age_rating"))
        {
            std::string rating = StrOf(PickLanguage(v, v->IsObject() ? I18nCurrent() : std::string()));
            if (!rating.empty())
                return rating;
        }
    if (!WantsRemote(item) || (g_config.metadataUrl.empty() && !g_config.storeMetadata))
        return "";
    std::lock_guard<std::mutex> lock(s_lock);
    if (!s_agesLoaded)
        LoadAgesLocked();
    auto found = s_ages.find(item.titleId);
    return found == s_ages.end() ? "" : found->second;
}
#endif
