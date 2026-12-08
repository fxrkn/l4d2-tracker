#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

// Read-only access to a Valve VPK package (v1/v2): either a "pak01_dir.vpk" with numbered
// archives next to it, or a single-file addon .vpk.
class VpkArchive {
public:
    bool Open(const std::string& path);
    bool Read(const std::string& path, std::string& out) const;   // path like "missions/campaign1.txt"
    std::vector<std::string> List(const std::string& dirPrefix, const std::string& ext) const;
    const std::string& FilePath() const { return path_; }

private:
    struct Entry {
        uint16_t archive = 0;
        uint32_t offset = 0;
        uint32_t length = 0;
        std::string preload;
    };
    std::string path_;
    std::string archiveBase_;   // ".../pak01" for numbered archives
    uint64_t dataStart_ = 0;    // where 0x7FFF (inline) data begins in the dir file
    std::unordered_map<std::string, Entry> entries_;
};
