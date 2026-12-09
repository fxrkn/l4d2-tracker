#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

struct App;

// Feature packages: add-ons you can install and remove, like mods.
//
// A package is a folder in features\ next to the exe:
//   features\<id>\feature.ini         id, name, description (name.tr, description.tr ...), and what it may do
//   features\<id>\main.lua            its code (a Lua script, see docs\features.md)
//   features\<id>\locales\<code>.po   its translations (optional)
//   features\<id>\*.exe               programs it runs (optional, listed in feature.ini)
//
// Delete the folder and the package is gone: nothing of it is in the tracker. Scripts run in a sandbox:
// no files, no other programs, no network except what feature.ini lists, and they never see the Steam
// API key. Programs can do anything a program can, so a package that has them asks you first, and again
// whenever one of them changes. Turning a package on and off is in Settings > Features; its settings go
// into config.ini as "<id>.<name>=..." ("<id>.enabled" is on / off, "<id>.allowed" the programs you allowed).
class Feature {
public:
    virtual ~Feature() = default;
    virtual void Start(App&) = 0;               // turned on (or at startup while on)
    virtual void Stop(App&) = 0;                // turned off, or the tracker is closing
    virtual void Update(App&) = 0;              // about once a second while on
    virtual std::string TabTitle() = 0;         // its tab's title, "" for none
    virtual void DrawTab(App&) = 0;
    virtual void DrawSettings(App&) = 0;        // in Settings > Features, while on
    virtual std::string Error() = 0;            // why it stopped ("" while it works)
    virtual std::vector<std::string> Log() = 0; // what its script printed, latest last
};

// An installed package: a folder in features\ with a feature.ini.
struct FeatureInfo {
    std::string id;
    std::string dir;                    // full path of its folder
    std::map<std::string, std::string> values;
    std::vector<std::string> network;   // https sites it may connect to (host names)
    bool servers = false;               // may ask game servers about themselves (A2S over UDP)
    std::string discord;                // Discord application id: may show what you play on Discord
    std::vector<std::string> programs;  // programs in its folder it runs
    std::string problem;                // why it can't be used ("" if it can)
    std::shared_ptr<Feature> impl;      // null if it can't be used
    bool on = false;
    bool allowed = false;               // you allowed its programs as they are now (or it has none)

    std::string Name() const;           // in the current language if the file has it
    std::string Description() const;
    std::string ProgramsHash() const;   // "<program>:<sha256>,..." as the files are now
};

// Reads features\*\feature.ini. Returns problems (empty if none).
std::string LoadFeatures(const std::string& dir, std::vector<FeatureInfo>& out);

// SHA-256 of a file in hex, "" if it can't be read.
std::string FileSha256(const std::string& path);

// The package runtime (luahost.cpp).
std::shared_ptr<Feature> MakeLuaFeature(const FeatureInfo& info);
