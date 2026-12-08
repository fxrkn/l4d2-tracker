#pragma once
#include <cstdint>
#include <string>

std::wstring Widen(const std::string& s);
std::string Narrow(const std::wstring& w);

int64_t NowUnix();
std::string FormatDate(int64_t unixTime);       // "2026-12-04 21:15"
std::string FormatDay(int64_t unixTime);        // "2026-12-04"
std::string FormatAgo(int64_t unixTime);        // "3 days ago"
std::string FormatDuration(int64_t seconds);    // "2 h 15 min"

// "STEAM_1:0:123" or "[U:1:246]" -> SteamID64, 0 if it is neither.
uint64_t ParseSteamId(const std::string& s);

// The logged-in Steam user, from the registry; 0 if Steam is not running.
uint64_t GetSelfSteamId();

std::string ExeDir();
std::string ToLowerAscii(std::string s);
std::string Trim(const std::string& s);

// Console text is mostly UTF-8, but some players' chat arrives in their Windows code page.
// Keeps valid UTF-8 as is and reads every other byte as Windows-1254 (Turkish, a superset of Latin-1's letters).
std::string FixTextEncoding(const std::string& s);

// Reads the code point at s[i] and moves i past it; an invalid byte is returned as itself (one byte).
uint32_t NextCodePoint(const std::string& s, size_t& i);
// True if the text has Chinese / Japanese / Korean characters (typical of Asian servers' names).
bool HasCjk(const std::string& s);
