#include "vpk.h"
#include "util.h"

#include <cstdio>
#include <cstring>
#include <fstream>

static bool ReadCString(const std::string& buf, size_t& pos, std::string& out) {
    size_t end = buf.find('\0', pos);
    if (end == std::string::npos) return false;
    out.assign(buf, pos, end - pos);
    pos = end + 1;
    return true;
}

template <typename T>
static bool ReadPod(const std::string& buf, size_t& pos, T& out) {
    if (pos + sizeof(T) > buf.size()) return false;
    memcpy(&out, buf.data() + pos, sizeof(T));
    pos += sizeof(T);
    return true;
}

bool VpkArchive::Open(const std::string& path) {
    path_ = path;
    entries_.clear();
    std::ifstream in(Widen(path), std::ios::binary);
    if (!in) return false;

    uint32_t header[3] = {};
    in.read((char*)header, sizeof(header));
    if (!in || header[0] != 0x55AA1234 || (header[1] != 1 && header[1] != 2)) return false;
    uint32_t treeSize = header[2];
    uint64_t headerSize = header[1] == 2 ? 28 : 12;
    if (treeSize == 0 || treeSize > 256u * 1024 * 1024) return false;

    std::string tree(treeSize, '\0');
    in.seekg((std::streamoff)headerSize);
    in.read(tree.data(), treeSize);
    if (!in) return false;
    dataStart_ = headerSize + treeSize;

    const std::string suffix = "_dir.vpk";
    std::string lower = ToLowerAscii(path);
    if (lower.size() > suffix.size() && lower.compare(lower.size() - suffix.size(), suffix.size(), suffix) == 0)
        archiveBase_ = path.substr(0, path.size() - suffix.size());

    size_t pos = 0;
    std::string ext, dir, name;
    while (ReadCString(tree, pos, ext) && !ext.empty()) {
        while (ReadCString(tree, pos, dir) && !dir.empty()) {
            while (ReadCString(tree, pos, name) && !name.empty()) {
                uint32_t crc;
                uint16_t preloadSize, archive, terminator;
                uint32_t offset, length;
                if (!ReadPod(tree, pos, crc) || !ReadPod(tree, pos, preloadSize) || !ReadPod(tree, pos, archive) ||
                    !ReadPod(tree, pos, offset) || !ReadPod(tree, pos, length) || !ReadPod(tree, pos, terminator) ||
                    pos + preloadSize > tree.size())
                    return !entries_.empty();
                Entry e;
                e.archive = archive;
                e.offset = offset;
                e.length = length;
                e.preload.assign(tree, pos, preloadSize);
                pos += preloadSize;
                std::string full = (dir == " " ? "" : dir + "/") + name + "." + ext;
                entries_[ToLowerAscii(full)] = std::move(e);
            }
        }
    }
    return true;
}

bool VpkArchive::Read(const std::string& path, std::string& out) const {
    auto it = entries_.find(ToLowerAscii(path));
    if (it == entries_.end()) return false;
    const Entry& e = it->second;
    out = e.preload;
    if (e.length == 0) return true;

    std::string file;
    uint64_t offset = e.offset;
    if (e.archive == 0x7FFF) {
        file = path_;
        offset += dataStart_;
    } else {
        if (archiveBase_.empty()) return false;
        char num[16];
        snprintf(num, sizeof(num), "_%03u.vpk", (unsigned)e.archive);
        file = archiveBase_ + num;
    }
    std::ifstream in(Widen(file), std::ios::binary);
    if (!in) return false;
    in.seekg((std::streamoff)offset);
    size_t base = out.size();
    out.resize(base + e.length);
    in.read(out.data() + base, e.length);
    return (bool)in;
}

std::vector<std::string> VpkArchive::List(const std::string& dirPrefix, const std::string& ext) const {
    std::vector<std::string> out;
    std::string prefix = ToLowerAscii(dirPrefix), suffix = "." + ToLowerAscii(ext);
    for (const auto& [p, e] : entries_) {
        if (p.compare(0, prefix.size(), prefix) != 0) continue;
        if (p.size() < suffix.size() || p.compare(p.size() - suffix.size(), suffix.size(), suffix) != 0) continue;
        out.push_back(p);
    }
    return out;
}
