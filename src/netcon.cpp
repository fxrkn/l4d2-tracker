#include "netcon.h"
#include "util.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <chrono>

// ---------------------------------------------------------------- StatusParser
//
// L4D2 `status` output looks like:
//   hostname: Left 4 Dead 2
//   version : 2.2.4.3 ...
//   udp/ip  : 192.168.1.5:27015
//   map     : c1m1_hotel at: 0 x, 0 y, 0 z
//   players : 3 humans, 5 bots (8 max) ...
//   # userid name uniqueid connected ping loss state rate adr
//   #  2 1 "Name" STEAM_1:0:123456 12:34 50 0 active 30000 1.2.3.4:27005
//   #  5 "Coach" BOT active
//   #end

void StatusParser::Emit() {
    if (onSnapshot) onSnapshot(cur_);
    cur_ = StatusSnapshot{};
    inStatus_ = inPlayers_ = false;
}

void StatusParser::Flush() {
    if (inPlayers_) Emit();
    else if (inStatus_) { cur_ = StatusSnapshot{}; inStatus_ = false; }
}

static bool StartsWith(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

void StatusParser::Feed(const std::string& rawLine) {
    std::string line = Trim(rawLine);
    if (line.empty()) return;

    if (StartsWith(line, "Not connected to server")) {
        Flush();
        StatusSnapshot s;
        s.connected = false;
        if (onSnapshot) onSnapshot(s);
        return;
    }

    if (inPlayers_) {
        if (line == "#end") { Emit(); return; }
        if (line[0] != '#') { Emit(); /* fall through: may start a new block */ }
        else {
            size_t q1 = line.find('"');
            size_t q2 = line.rfind('"');
            if (q1 == std::string::npos || q2 <= q1) return;
            StatusPlayer p;
            p.name = line.substr(q1 + 1, q2 - q1 - 1);
            std::string rest = Trim(line.substr(q2 + 1));
            p.uniqueId = rest.substr(0, rest.find_first_of(" \t"));
            p.bot = p.uniqueId == "BOT";
            if (!p.bot) p.steamId = ParseSteamId(p.uniqueId);
            cur_.players.push_back(std::move(p));
            return;
        }
    }

    if (StartsWith(line, "# userid") || StartsWith(line, "#userid")) {
        inStatus_ = true;
        inPlayers_ = true;
        cur_.connected = true;
        return;
    }

    size_t colon = line.find(':');
    if (colon == std::string::npos) return;
    std::string key = Trim(line.substr(0, colon));
    std::string val = Trim(line.substr(colon + 1));

    if (key == "hostname") {
        Flush();
        inStatus_ = true;
        cur_.hostname = val;
    } else if (inStatus_ && key == "udp/ip") {
        cur_.address = val.substr(0, val.find_first_of(" \t"));
    } else if (inStatus_ && key == "map") {
        cur_.map = val.substr(0, val.find_first_of(" \t"));
    }
}

// ---------------------------------------------------------------- Netcon

void Netcon::Start(int port, const std::string& password, int pollSeconds, Callback onSnapshot, LineCallback onLine) {
    Stop();
    port_ = port;
    password_ = password;
    pollSeconds_ = pollSeconds;
    parser_ = StatusParser{};
    parser_.onSnapshot = std::move(onSnapshot);
    onLine_ = std::move(onLine);
    running_ = true;
    thread_ = std::thread(&Netcon::Run, this);
}

void Netcon::Stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
    connected_ = false;
}

static int64_t SteadyMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void Netcon::PollFastFor(int seconds) { fastUntilMs_ = SteadyMs() + seconds * 1000LL; }

void Netcon::SendCommand(const std::string& command) {
    std::lock_guard<std::mutex> lk(commandsMu_);
    commands_.push_back(command);
}

static bool SendLine(SOCKET s, const std::string& text) {
    std::string data = text + "\n";
    return send(s, data.c_str(), (int)data.size(), 0) == (int)data.size();
}

void Netcon::Run() {
    using clock = std::chrono::steady_clock;
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);

    while (running_) {
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons((u_short)port_);
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

        if (s == INVALID_SOCKET || connect(s, (sockaddr*)&addr, sizeof(addr)) != 0) {
            if (s != INVALID_SOCKET) closesocket(s);
            connected_ = false;
            for (int i = 0; i < 30 && running_; ++i) Sleep(100);   // game not running yet: retry in 3 s
            continue;
        }

        connected_ = true;
        {   // commands from before this connection are out of date
            std::lock_guard<std::mutex> lk(commandsMu_);
            commands_.clear();
        }
        if (!password_.empty()) SendLine(s, "PASS " + password_);

        std::string buf;
        auto lastPoll = clock::now() - std::chrono::hours(1);
        while (running_) {
            std::vector<std::string> commands;
            {
                std::lock_guard<std::mutex> lk(commandsMu_);
                commands.swap(commands_);
            }
            bool sent = true;
            for (const std::string& c : commands) sent = sent && SendLine(s, c);
            if (!sent) break;

            int interval = SteadyMs() < fastUntilMs_ ? 1 : pollSeconds_;
            if (clock::now() - lastPoll >= std::chrono::seconds(interval)) {
                // No Flush here: the game sends console output to every netcon client, so another
                // client's `status` may be arriving right now; cutting it would lose its header.
                if (!SendLine(s, "status")) break;
                lastPoll = clock::now();
            }

            fd_set rs;
            FD_ZERO(&rs);
            FD_SET(s, &rs);
            timeval tv{0, 200000};
            int r = select(0, &rs, nullptr, nullptr, &tv);
            if (r < 0) break;
            if (r == 0) continue;

            char tmp[8192];
            int n = recv(s, tmp, sizeof(tmp), 0);
            if (n <= 0) break;
            buf.append(tmp, n);

            size_t pos;
            while ((pos = buf.find('\n')) != std::string::npos) {
                std::string line = FixTextEncoding(buf.substr(0, pos));
                buf.erase(0, pos + 1);
                // Some chat lines come without a line break, so our `status` output gets glued to them:
                // "Name :  hello thereHostname: Valve ..." -> split it back into two lines.
                std::vector<std::pair<std::string, bool>> lines;   // text, cut
                size_t glued = line.find("hostname: ");
                if (glued != std::string::npos && glued > 0) {
                    lines.push_back({line.substr(0, glued), true});
                    lines.push_back({line.substr(glued), false});
                } else {
                    lines.push_back({std::move(line), false});
                }
                for (const auto& [l, cut] : lines) {
                    parser_.Feed(l);
                    if (onLine_) onLine_(l, cut);
                }
            }
            if (buf.size() > 1 << 20) buf.clear();
        }

        closesocket(s);
        connected_ = false;
        parser_.Flush();
    }
    WSACleanup();
}
