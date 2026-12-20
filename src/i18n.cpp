#include "i18n.hpp"
#include "assets.hpp"
#include "json.hpp"
#include "log.hpp"

#include <map>
#include <unordered_map>
#ifdef HOST_SMOKE
#include <mutex>
#include <set>
#endif

#ifndef APP0_DIR
#define APP0_DIR "/app0"
#endif

#ifndef HOST_SMOKE
#include <orbis/SystemService.h>
#endif

namespace
{
const std::vector<LanguageInfo> kLanguages = {
    {"en", "English"},          {"es", "Español"},        {"fr", "Français"},         {"de", "Deutsch"},
    {"it", "Italiano"},         {"pt-PT", "Português"},   {"pt-BR", "Português (Brasil)"}, {"nl", "Nederlands"},
    {"pl", "Polski"},           {"ru", "Русский"},        {"tr", "Türkçe"},           {"ja", "日本語"},
    {"ko", "한국어"},            {"zh-Hans", "简体中文"},    {"zh-Hant", "繁體中文"},
};

struct Entry
{
    std::string text;                       // plain translation
    std::map<std::string, std::string> forms; // plural forms (one/few/many/other)
};

std::map<std::string, std::string> s_files; // code -> JSON text (read before the jailbreak)
std::map<std::string, std::string> s_cjkFonts; // font file -> data
std::unordered_map<std::string, Entry> s_table;
std::string s_current = "en";

// System language (ORBIS_SYSTEM_SERVICE_PARAM_ID_LANG) -> our code.
std::string SystemLanguage()
{
#ifndef HOST_SMOKE
    int32_t lang = 1;
    if (sceSystemServiceParamGetInt(ORBIS_SYSTEM_SERVICE_PARAM_ID_LANG, &lang) != 0)
        return "en";
    switch (lang)
    {
    case 0: return "ja";
    case 2: case 22: return "fr";
    case 3: case 20: return "es";
    case 4: return "de";
    case 5: return "it";
    case 6: return "nl";
    case 7: return "pt-PT";
    case 17: return "pt-BR";
    case 8: return "ru";
    case 9: return "ko";
    case 10: return "zh-Hant";
    case 11: return "zh-Hans";
    case 16: return "pl";
    case 19: return "tr";
    default: return "en";
    }
#else
    return "en";
#endif
}

const char *CjkFontFor(const std::string &code)
{
    if (code == "ja")
        return "NotoSansJP-UI.otf";
    if (code == "ko")
        return "NotoSansKR-UI.otf";
    if (code == "zh-Hans")
        return "NotoSansSC-UI.otf";
    if (code == "zh-Hant")
        return "NotoSansTC-UI.otf";
    return nullptr;
}

// CLDR plural category for the languages we ship.
const char *PluralCategory(const std::string &code, long long n)
{
    long long a = n < 0 ? -n : n;
    if (code == "ja" || code == "ko" || code == "zh-Hans" || code == "zh-Hant" || code == "tr")
        return code == "tr" ? (a == 1 ? "one" : "other") : "other";
    if (code == "fr" || code == "pt-BR")
        return a <= 1 ? "one" : "other";
    if (code == "ru")
    {
        long long m10 = a % 10, m100 = a % 100;
        if (m10 == 1 && m100 != 11)
            return "one";
        if (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14))
            return "few";
        return "many";
    }
    if (code == "pl")
    {
        long long m10 = a % 10, m100 = a % 100;
        if (a == 1)
            return "one";
        if (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14))
            return "few";
        return "many";
    }
    return a == 1 ? "one" : "other";
}

template <class List> std::string Replace(std::string text, const List &args)
{
    int i = 0;
    for (const std::string &arg : args)
    {
        std::string key = "{" + std::to_string(i++) + "}";
        size_t pos;
        while ((pos = text.find(key)) != std::string::npos)
            text.replace(pos, key.size(), arg);
    }
    return text;
}
} // namespace

const std::vector<LanguageInfo> &Languages()
{
    return kLanguages;
}

void I18nPreload()
{
    for (const LanguageInfo &l : kLanguages)
    {
        if (std::string(l.code) == "en")
            continue; // English is the source text
        std::string data;
        std::string path = std::string(APP0_DIR "/assets/lang/") + l.code + ".json";
        if (ReadAssetFile(path.c_str(), data))
            s_files[l.code] = data;
        const char *font = CjkFontFor(l.code);
        if (font && !s_cjkFonts.count(font))
        {
            std::string fontData;
            std::string fontPath = std::string(APP0_DIR "/assets/fonts/") + font;
            if (ReadAssetFile(fontPath.c_str(), fontData))
                s_cjkFonts[font] = fontData;
        }
    }
}

std::string I18nSelect(const std::string &choice)
{
    std::string code = choice.empty() || choice == "auto" ? SystemLanguage() : choice;
    s_table.clear();
    s_current = "en";
    auto it = s_files.find(code);
    if (code != "en" && it != s_files.end())
    {
        JValue doc;
        std::string error;
        if (JsonParse(it->second.data(), it->second.size(), doc, &error) && doc.IsObject())
        {
            for (size_t i = 0; i < doc.keys.size(); i++)
            {
                const JValue &v = doc.items[i];
                Entry e;
                if (v.IsObject())
                    for (size_t k = 0; k < v.keys.size(); k++)
                        e.forms[v.keys[k]] = v.items[k].Str();
                else
                    e.text = v.Str();
                if (!e.text.empty() || !e.forms.empty())
                    s_table[doc.keys[i]] = e;
            }
            s_current = code;
        }
        else
            LogFmt(LOG_ERROR, "Language %s: %s", code.c_str(), error.c_str());
    }
    LogFmt(LOG_INFO, "Language: %s (setting \"%s\", %zu strings)", s_current.c_str(), choice.c_str(), s_table.size());
    return s_current;
}

std::string I18nCurrent()
{
    return s_current;
}

bool I18nNeedsCjkFont()
{
    return CjkFontFor(s_current) != nullptr;
}

const std::string &I18nCjkFontData()
{
    static const std::string none;
    const char *font = CjkFontFor(s_current);
    if (!font)
        return none;
    auto it = s_cjkFonts.find(font);
    return it == s_cjkFonts.end() ? none : it->second;
}

const char *T(const char *english)
{
    if (s_table.empty())
        return english;
    auto it = s_table.find(english);
    if (it == s_table.end() || it->second.text.empty())
    {
#ifdef HOST_SMOKE
        // Host smoke run: list every lookup that has no translation, once (grep I18N-MISS).
        static std::mutex missMutex;
        static std::set<std::string> missed;
        std::lock_guard<std::mutex> lock(missMutex);
        if (missed.insert(std::string(s_current) + "|" + english).second)
            LogFmt(LOG_INFO, "I18N-MISS [%s] %s", s_current.c_str(), english);
#endif
        return english;
    }
    return it->second.text.c_str();
}

std::string TF(const char *english, std::initializer_list<std::string> args)
{
    return Replace(T(english), args);
}

std::string TFv(const char *english, const std::vector<std::string> &args)
{
    return Replace(T(english), args);
}

std::string TN(long long n, const char *englishOne, const char *englishOther)
{
    std::string text = n == 1 ? englishOne : englishOther;
    auto it = s_table.find(englishOther);
    if (it != s_table.end())
    {
        const Entry &e = it->second;
        if (!e.forms.empty())
        {
            auto f = e.forms.find(PluralCategory(s_current, n));
            if (f == e.forms.end())
                f = e.forms.find("other");
            if (f != e.forms.end())
                text = f->second;
        }
        else if (!e.text.empty())
            text = e.text;
    }
    return Replace(text, std::vector<std::string>{std::to_string(n)});
}
