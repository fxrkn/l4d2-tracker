#pragma once
#include <string>
#include <unordered_map>
#include <vector>

// Translations. English is built in; other languages are gettext .po files in the "locales" folder
// next to the exe (locales\tr.po, ...). locales\template.pot lists every text; it is made from the
// source with tools\make-pot.ps1.
//
// T("English text") returns the text in the current language, or the English text if it has no
// translation. "Label##id" keeps its "##id" part, so ImGui ids stay unique. Returned pointers stay
// valid until the language changes.

struct LocaleInfo {
    std::string code;   // "en", "tr", ... (the file name)
    std::string name;   // "English", "Türkçe" (X-Language-Name in the .po header)
    int translated = 0;
};

// Reads locales\*.po; returns problems (empty if none). Keeps the current language if it still exists.
std::string LoadLocales(const std::string& dir);
const std::vector<LocaleInfo>& Locales();   // English first
// Switches language; an unknown code means English. Returns false if the code wasn't found.
bool SetLocale(const std::string& code);
const std::string& CurrentLocale();
int LocaleGeneration();   // changes when the language changes

const char* T(const char* english);
// For texts built at run time (std::string).
std::string Tr(const std::string& english);
// printf into a std::string: Fmt(T("%d players"), n). Translations keep the same %s / %d, in the same order.
std::string Fmt(const char* fmt, ...);

// A feature package's own translations (features\<id>\locales\<code>.po): English text -> translation.
// Returns problems (empty if none); a missing file is not one.
std::string ReadTranslations(const std::string& poFile, std::unordered_map<std::string, std::string>& out);

// Marks a text for the template without translating it here (arrays of labels; translate with T() where shown).
#define N_(s) s
