#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct StatusPlayer {
    std::string name;
    std::string uniqueId;
    uint64_t steamId = 0;
    bool bot = false;
};

struct StatusSnapshot {
    bool connected = false;   // false: "Not connected to server" (main menu)
    std::string hostname;
    std::string address;
    std::string map;
    std::vector<StatusPlayer> players;
};

// Turns console lines of the `status` command into snapshots.
class StatusParser {
public:
    std::function<void(const StatusSnapshot&)> onSnapshot;
    void Feed(const std::string& line);
    void Flush();   // emit a snapshot whose end marker never came

private:
    void Emit();
    bool inStatus_ = false;
    bool inPlayers_ = false;
    StatusSnapshot cur_;
};

// Connects to the game's console (-netconport) and asks for `status` every few seconds.
// Reads only what the game prints to its own console; it never touches game memory.
class Netcon {
public:
    using Callback = std::function<void(const StatusSnapshot&)>;
    // cut: the line had no line break of its own and something else was glued to it (the game stopped
    // printing it part way, e.g. at a letter like ş it can't write to the console).
    using LineCallback = std::function<void(const std::string&, bool cut)>;
    ~Netcon() { Stop(); }
    // onLine receives every console line (chat, connects, ...), onSnapshot each parsed `status`.
    void Start(int port, const std::string& password, int pollSeconds, Callback onSnapshot, LineCallback onLine);
    void Stop();
    bool Connected() const { return connected_; }
    // Ask for `status` every second for a while (e.g. while joining a server). Safe from any thread.
    void PollFastFor(int seconds);
    // Runs a console command in the game (e.g. "disconnect"). Safe from any thread.
    void SendCommand(const std::string& command);

private:
    std::mutex commandsMu_;
    std::vector<std::string> commands_;
    void Run();
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> connected_{false};
    std::atomic<int64_t> fastUntilMs_{0};
    int port_ = 2121;
    int pollSeconds_ = 5;
    std::string password_;
    StatusParser parser_;
    LineCallback onLine_;
};
