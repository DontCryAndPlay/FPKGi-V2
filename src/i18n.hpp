#pragma once

#include <initializer_list>
#include <string>
#include <vector>

// UI translations. Every user-facing string is written in English in the code and looked up by
// that text (its id): assets/lang/<code>.json maps it to the translation; a missing key falls back
// to English. Placeholders are {0}, {1}...; plurals are objects {"one": .., "few": .., "many": ..,
// "other": ..} keyed by the English "other" form. Logs and traces stay in English (no T()).

struct LanguageInfo
{
    const char *code; // file name in assets/lang
    const char *name; // in its own language, for Settings
};
const std::vector<LanguageInfo> &Languages(); // English first

// Reads the language files (call before leaving the sandbox, with the other /app0 assets).
void I18nPreload();
// choice: "auto" (system language) or a code from Languages(). Returns the code in use.
std::string I18nSelect(const std::string &choice);
std::string I18nCurrent();
bool I18nNeedsCjkFont(); // the current language needs the CJK font (ja, ko, zh-*)
const std::string &I18nCjkFontData(); // that font, "" if none

const char *T(const char *english);
// T() then {0}, {1}... replaced in order.
std::string TF(const char *english, std::initializer_list<std::string> args);
std::string TFv(const char *english, const std::vector<std::string> &args);
// Plural: one/other English forms; {0} is replaced by n.
std::string TN(long long n, const char *englishOne, const char *englishOther);
