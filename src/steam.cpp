#include "steam.h"
#include "db.h"
#include "util.h"

#include <windows.h>
#include <winhttp.h>
#include <wincodec.h>
#include <d3d11.h>
#include <fstream>
#include <functional>
#include <sstream>
#include <unordered_map>

#include "json.hpp"
using json = nlohmann::json;

// ---------------------------------------------------------------- HTTP

static bool HttpGet(const std::string& url, std::string& body, DWORD& status) {
    body.clear();
    status = 0;
    std::wstring wurl = Widen(url);

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256], path[4096];
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 4096;
    wchar_t extra[4096];
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = 4096;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) return false;
    std::wstring fullPath = std::wstring(path, uc.dwUrlPathLength) + std::wstring(extra, uc.dwExtraInfoLength);

    HINTERNET session = WinHttpOpen(L"L4D2Tracker/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return false;
    WinHttpSetTimeouts(session, 5000, 5000, 10000, 15000);
    HINTERNET conn = WinHttpConnect(session, std::wstring(host, uc.dwHostNameLength).c_str(), uc.nPort, 0);
    HINTERNET req = conn ? WinHttpOpenRequest(conn, L"GET", fullPath.c_str(), nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                         : nullptr;
    bool ok = req && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
              WinHttpReceiveResponse(req, nullptr);
    if (ok) {
        DWORD size = sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &size, WINHTTP_NO_HEADER_INDEX);
        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(req, &avail) && avail > 0) {
            std::string chunk(avail, '\0');
            DWORD read = 0;
            if (!WinHttpReadData(req, chunk.data(), avail, &read) || read == 0) break;
            body.append(chunk.data(), read);
        }
    }
    if (req) WinHttpCloseHandle(req);
    if (conn) WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return ok;
}

// ---------------------------------------------------------------- SteamFetcher

void SteamFetcher::Start(Db* db, const std::string& apiKey, uint64_t selfId) {
    db_ = db;
    selfId_ = selfId;
    key_ = apiKey;
    running_ = true;
    thread_ = std::thread(&SteamFetcher::Run, this);
}

void SteamFetcher::Stop() {
    running_ = false;
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void SteamFetcher::SetKey(const std::string& apiKey) {
    std::lock_guard<std::mutex> lk(mu_);
    key_ = apiKey;
    error_.clear();
    nextFriends_ = 0;
}

void SteamFetcher::Enqueue(uint64_t sid) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!queued_.insert(sid).second) return;
        queue_.push_back(sid);
    }
    cv_.notify_all();
}

std::string SteamFetcher::LastError() {
    std::lock_guard<std::mutex> lk(mu_);
    return error_;
}

size_t SteamFetcher::Pending() {
    std::lock_guard<std::mutex> lk(mu_);
    return queue_.size();
}

void SteamFetcher::RefreshFriendsSoon() {
    std::lock_guard<std::mutex> lk(mu_);
    nextFriends_ = 0;
}

std::string SteamFetcher::FriendsStatus() {
    std::lock_guard<std::mutex> lk(mu_);
    return friendsStatus_;
}

static int64_t JInt(const json& j, const char* k, int64_t def = 0) {
    auto it = j.find(k);
    if (it == j.end()) return def;
    if (it->is_number()) return it->get<int64_t>();
    if (it->is_boolean()) return it->get<bool>() ? 1 : 0;
    return def;
}

static std::string JStr(const json& j, const char* k) {
    auto it = j.find(k);
    return (it != j.end() && it->is_string()) ? it->get<std::string>() : std::string();
}

// Your friends list: works when it is visible to the key's owner (your own key) or public.
void SteamFetcher::FetchFriends(const std::string& key) {
    std::string body, status;
    DWORD http = 0;
    std::string url = "https://api.steampowered.com/ISteamUser/GetFriendList/v1/?key=" + key +
                      "&steamid=" + std::to_string(selfId_) + "&relationship=friend";
    bool ok = false;
    if (HttpGet(url, body, http) && http == 200) {
        json j = json::parse(body, nullptr, false);
        if (!j.is_discarded() && j.contains("friendslist") && j["friendslist"].contains("friends")) {
            std::vector<std::pair<uint64_t, int64_t>> friends;
            for (const json& f : j["friendslist"]["friends"])
                friends.push_back({strtoull(JStr(f, "steamid").c_str(), nullptr, 10), JInt(f, "friend_since")});
            db_->SetFriends(friends);
            status = std::to_string(friends.size()) + " friends loaded";
            ok = true;
        }
    }
    if (!ok)
        status = http == 401 || http == 403 ? "friends list is private" : "couldn't load the friends list";
    std::lock_guard<std::mutex> lk(mu_);
    friendsStatus_ = status;
    nextFriends_ = NowUnix() + (ok ? 3600 : 900);
}

void SteamFetcher::Run() {
    const std::string api = "https://api.steampowered.com";
    while (running_) {
        {
            std::string key;
            bool due = false;
            {
                std::lock_guard<std::mutex> lk(mu_);
                due = selfId_ && !key_.empty() && NowUnix() >= nextFriends_;
                key = key_;
            }
            if (due) FetchFriends(key);
        }
        std::vector<uint64_t> batch;
        std::string key;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait_for(lk, std::chrono::seconds(1), [&] { return !running_ || !queue_.empty(); });
            if (!running_) break;
            if (queue_.empty()) continue;
            if (key_.empty()) { error_ = "No Steam API key set."; continue; }
            while (!queue_.empty() && batch.size() < 100) {
                batch.push_back(queue_.front());
                queue_.pop_front();
            }
            key = key_;
        }

        std::string ids;
        for (uint64_t sid : batch) ids += (ids.empty() ? "" : ",") + std::to_string(sid);

        std::unordered_map<uint64_t, ProfileData> data;
        std::string err;
        std::string body;
        DWORD status = 0;

        if (HttpGet(api + "/ISteamUser/GetPlayerSummaries/v2/?key=" + key + "&steamids=" + ids, body, status) &&
            status == 200) {
            json j = json::parse(body, nullptr, false);
            if (!j.is_discarded() && j.contains("response") && j["response"].contains("players")) {
                for (const json& p : j["response"]["players"]) {
                    uint64_t sid = strtoull(JStr(p, "steamid").c_str(), nullptr, 10);
                    ProfileData& d = data[sid];
                    d.persona = JStr(p, "personaname");
                    d.avatarUrl = JStr(p, "avatarmedium");
                    d.profileUrl = JStr(p, "profileurl");
                    d.country = JStr(p, "loccountrycode");
                    d.timeCreated = JInt(p, "timecreated");
                    d.visibility = (int)JInt(p, "communityvisibilitystate");
                }
            }
        } else {
            err = (status == 401 || status == 403) ? "Steam API key rejected (HTTP " + std::to_string(status) + ")."
                                                   : "Steam API unreachable (HTTP " + std::to_string(status) + ").";
        }

        if (err.empty() &&
            HttpGet(api + "/ISteamUser/GetPlayerBans/v1/?key=" + key + "&steamids=" + ids, body, status) &&
            status == 200) {
            json j = json::parse(body, nullptr, false);
            if (!j.is_discarded() && j.contains("players")) {
                for (const json& p : j["players"]) {
                    std::string s = JStr(p, "SteamId");
                    if (s.empty()) continue;
                    ProfileData& d = data[strtoull(s.c_str(), nullptr, 10)];
                    d.vacBans = (int)JInt(p, "NumberOfVACBans");
                    d.gameBans = (int)JInt(p, "NumberOfGameBans");
                    d.daysSinceBan = (int)JInt(p, "DaysSinceLastBan");
                    d.communityBanned = JInt(p, "CommunityBanned") != 0;
                }
            }
        }

        if (err.empty()) {
            for (auto& [sid, d] : data) {
                if (!running_) break;
                if (d.visibility != 3) continue;  // private profile: games list is hidden
                std::string url = api + "/IPlayerService/GetOwnedGames/v1/?key=" + key + "&steamid=" +
                                  std::to_string(sid) + "&include_played_free_games=1&appids_filter%5B0%5D=550";
                if (HttpGet(url, body, status) && status == 200) {
                    json j = json::parse(body, nullptr, false);
                    if (!j.is_discarded() && j.contains("response") && j["response"].contains("games")) {
                        for (const json& g : j["response"]["games"])
                            if (JInt(g, "appid") == 550) d.l4d2Minutes = JInt(g, "playtime_forever", -1);
                    }
                }
            }
            int64_t now = NowUnix();
            for (auto& [sid, d] : data)
                if (sid) db_->SaveProfile(sid, d, now);
        }

        std::lock_guard<std::mutex> lk(mu_);
        for (uint64_t sid : batch) queued_.erase(sid);
        error_ = err;
    }
}

// ---------------------------------------------------------------- AvatarCache

AvatarCache::~AvatarCache() {
    Stop();
    for (auto& [sid, e] : entries_)
        if (e.srv) e.srv->Release();
}

void AvatarCache::Start(const std::string& cacheDir) {
    dir_ = cacheDir;
    CreateDirectoryW(Widen(dir_).c_str(), nullptr);
    running_ = true;
    thread_ = std::thread(&AvatarCache::Run, this);
}

void AvatarCache::Stop() {
    running_ = false;
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

ID3D11ShaderResourceView* AvatarCache::Get(uint64_t sid, const std::string& url) {
    if (url.empty()) return nullptr;
    std::lock_guard<std::mutex> lk(mu_);
    Entry& e = entries_[sid];
    if (e.url != url) {   // first request, or the player changed avatar
        if (e.srv) { e.srv->Release(); e.srv = nullptr; }
        e = Entry{};
        e.url = url;
        queue_.emplace_back(sid, url);
        cv_.notify_all();
    }
    return e.srv;
}

void AvatarCache::Upload(ID3D11Device* device) {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& [sid, e] : entries_) {
        if (!e.ready || e.srv) continue;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = e.w;
        desc.Height = e.h;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sub{e.rgba.data(), (UINT)e.w * 4, 0};
        ID3D11Texture2D* tex = nullptr;
        if (SUCCEEDED(device->CreateTexture2D(&desc, &sub, &tex))) {
            device->CreateShaderResourceView(tex, nullptr, &e.srv);
            tex->Release();
        }
        e.ready = false;
        e.rgba.clear();
        e.rgba.shrink_to_fit();
    }
}

static bool DecodeImage(IWICImagingFactory* wic, const std::string& bytes, std::vector<uint8_t>& rgba, int& w, int& h) {
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    bool ok = false;
    if (SUCCEEDED(wic->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromMemory((BYTE*)bytes.data(), (DWORD)bytes.size())) &&
        SUCCEEDED(wic->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &dec)) &&
        SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0,
                                   WICBitmapPaletteTypeCustom))) {
        UINT uw = 0, uh = 0;
        conv->GetSize(&uw, &uh);
        if (uw > 0 && uh > 0 && uw <= 1024 && uh <= 1024) {
            rgba.resize((size_t)uw * uh * 4);
            ok = SUCCEEDED(conv->CopyPixels(nullptr, uw * 4, (UINT)rgba.size(), rgba.data()));
            w = (int)uw;
            h = (int)uh;
        }
    }
    if (conv) conv->Release();
    if (frame) frame->Release();
    if (dec) dec->Release();
    if (stream) stream->Release();
    return ok;
}

void AvatarCache::Run() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* wic = nullptr;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));

    while (running_) {
        std::pair<uint64_t, std::string> job;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&] { return !running_ || !queue_.empty(); });
            if (!running_) break;
            job = queue_.front();
            queue_.pop_front();
        }

        // Disk cache keyed by the URL, so a changed avatar is downloaded again.
        std::string file = dir_ + "\\" + std::to_string(std::hash<std::string>{}(job.second)) + ".jpg";
        std::string bytes;
        {
            std::ifstream in(Widen(file), std::ios::binary);
            if (in) bytes.assign(std::istreambuf_iterator<char>(in), {});
        }
        if (bytes.empty()) {
            DWORD status = 0;
            if (HttpGet(job.second, bytes, status) && status == 200 && !bytes.empty()) {
                std::ofstream out(Widen(file), std::ios::binary | std::ios::trunc);
                out.write(bytes.data(), (std::streamsize)bytes.size());
            } else {
                bytes.clear();
            }
        }

        std::vector<uint8_t> rgba;
        int w = 0, h = 0;
        bool ok = wic && !bytes.empty() && DecodeImage(wic, bytes, rgba, w, h);

        std::lock_guard<std::mutex> lk(mu_);
        auto it = entries_.find(job.first);
        if (it == entries_.end() || it->second.url != job.second) continue;   // superseded
        if (ok) {
            it->second.rgba = std::move(rgba);
            it->second.w = w;
            it->second.h = h;
            it->second.ready = true;
        } else {
            it->second.failed = true;
        }
    }

    if (wic) wic->Release();
    CoUninitialize();
}
