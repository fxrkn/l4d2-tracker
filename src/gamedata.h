#pragma once
#include "vpk.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

struct Chapter {
    std::string map;      // "c2m1_highway"
    std::string name;     // "Highway"
    std::string image;    // "maps/c2m1_highway" (under materials/vgui/)
};

struct Campaign {
    std::string key;      // mission "Name", e.g. "L4D2C2"
    std::string title;    // "Dark Carnival"
    std::string image;    // "maps/c2"
    std::vector<Chapter> chapters;   // coop order
    bool official = false;
};

// Campaign and map info read from the installed game (mission files, localization, VTF images):
// nothing is bundled, so custom campaigns from addons work the same way.
class GameData {
public:
    // gameDirOverride: the "Left 4 Dead 2" folder; empty = find it through Steam.
    bool Load(const std::string& gameDirOverride);
    bool Loaded() const { return loaded_; }
    const std::string& GameDir() const { return gameDir_; }
    size_t CampaignCount() const { return campaigns_.size(); }
    const std::vector<Campaign>& Campaigns() const { return campaigns_; }

    // chapterIndex is 1-based; nullptr if the map belongs to no known campaign.
    const Campaign* CampaignForMap(const std::string& map, int* chapterIndex = nullptr) const;
    const Campaign* CampaignByKey(const std::string& key) const;
    // Campaign key for any map: the mission name, or "map:<name>" for unknown maps.
    std::string CampaignKeyForMap(const std::string& map) const;
    // "Dark Carnival 2/5: Fairgrounds" style text for a map.
    std::string DescribeMap(const std::string& map) const;
    std::string CampaignTitle(const std::string& key) const;

    bool ReadGameFile(const std::string& path, std::string& out) const;
    bool LoadVguiImage(const std::string& vguiImage, std::vector<uint8_t>& rgba, int& w, int& h) const;

private:
    void LoadLocalization();
    void LoadMissions(const std::string& text, bool official);
    std::string Localize(const std::string& token) const;

    bool loaded_ = false;
    std::string gameDir_;
    std::vector<std::string> looseDirs_;                       // searched first, in order
    std::vector<std::unique_ptr<VpkArchive>> vpks_;            // official content, in priority order
    std::vector<std::unique_ptr<VpkArchive>> addons_;
    std::unordered_map<std::string, std::string> loc_;         // lowercase token -> text
    std::vector<Campaign> campaigns_;
    std::unordered_map<std::string, std::pair<size_t, int>> mapIndex_;   // map -> (campaign, chapter)
};

std::string FindL4D2Dir();
