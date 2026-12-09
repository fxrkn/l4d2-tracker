#pragma once
#include <map>
#include <string>
#include <vector>

struct App;

// Optional features: packages you can add and remove.
//
// A feature is two folders:
//   src\features\<id>\          its code: a class derived from Feature, registered with REGISTER_FEATURE.
//                                build.bat builds every folder in there into the exe. An optional
//                                build-files.bat in it builds extra files (see the lobbies feature).
//   features\<id>\feature.ini   next to the exe: id, name, description (name.tr, description.tr ...),
//                                and any files the feature needs.
//
// The tracker offers a feature only while features\<id> is there: delete the folder and the feature is
// gone (its tab, its settings, its background work), put it back and it is offered again. Turning it on
// and off is in Settings > Features. A folder whose code isn't in this exe shows "needs a newer tracker".
//
// Its settings go into config.ini as "<id>.<name>=..." (Config::Get / Set...); "<id>.enabled" is on / off.
class Feature {
public:
    virtual ~Feature() = default;
    virtual const char* Id() const = 0;                       // its folder name
    virtual void Load(App&, const std::string& dir) {}        // at startup when installed; dir: features\<id>
    virtual void Update(App&) {}                              // about once a second while on
    virtual void Stop(App&) {}                                // turned off, or the tracker is closing
    virtual const char* TabTitle() const { return nullptr; }  // N_("Name###id") for a tab of its own
    virtual void DrawTab(App&) {}
    virtual void DrawSettings(App&) {}                        // in Settings > Features, while on
};

std::vector<Feature*>& FeatureRegistry();

struct FeatureRegistrar {
    explicit FeatureRegistrar(Feature* f) { FeatureRegistry().push_back(f); }
};
// In the feature's .cpp:  REGISTER_FEATURE(LobbiesFeature);
#define REGISTER_FEATURE(Class) \
    static Class g_feature_##Class; \
    static FeatureRegistrar g_featureReg_##Class(&g_feature_##Class)

// An installed feature: a folder in features\ with a feature.ini.
struct FeatureInfo {
    std::string id;
    std::string dir;              // full path of its folder
    std::map<std::string, std::string> values;
    Feature* impl = nullptr;      // its code; null if this exe doesn't have it
    bool on = false;              // turned on (and has its code)
    std::string Name() const;     // in the current language if the file has it
    std::string Description() const;
};

// Reads features\*\feature.ini. Returns problems (empty if none).
std::string LoadFeatures(const std::string& dir, std::vector<FeatureInfo>& out);
