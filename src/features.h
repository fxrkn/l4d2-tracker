#pragma once
#include <map>
#include <string>
#include <vector>

// Optional features live in the "features" folder next to the exe, one folder each, with their
// files and a feature.ini:
//
//   features\server-tools\feature.ini
//   features\server-tools\l4d2-lobbies.exe
//
// feature.ini: id, name, description, and optionally translated name.tr / description.tr ...
// A feature whose folder is missing is not offered. The tracker turns on the features it knows by id.
struct FeatureInfo {
    std::string id;
    std::string dir;   // full path of its folder
    std::map<std::string, std::string> values;
    std::string Name() const;          // in the current language if the file has it
    std::string Description() const;
};

// Reads features\*\feature.ini. Returns problems (empty if none).
std::string LoadFeatures(const std::string& dir, std::vector<FeatureInfo>& out);
const FeatureInfo* FindFeature(const std::vector<FeatureInfo>& features, const std::string& id);
