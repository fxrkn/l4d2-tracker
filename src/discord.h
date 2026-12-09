#pragma once
// Discord Rich Presence: "Playing L4D2 Tracker" plus a few lines on your Discord profile, through the
// Discord app's local pipe (\\.\pipe\discord-ipc-N). Nothing goes over the internet from here; the Discord
// app does that. One connection per Discord application id (a package names its own in feature.ini).
// Closing the connection (or the tracker) takes the presence away.

#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

class DiscordPresence {
public:
    enum class Status { Idle, Connecting, NotRunning, Connected, Refused };

    explicit DiscordPresence(std::string appId);
    ~DiscordPresence();
    DiscordPresence(const DiscordPresence&) = delete;
    DiscordPresence& operator=(const DiscordPresence&) = delete;

    // The "activity" object as JSON, or "" to clear it. Sent soon; Discord takes at most one every few
    // seconds, so quick changes are merged and only the last one is sent.
    void Set(const std::string& activityJson);

    // message: why Discord refused, or its last error about an activity
    Status GetStatus(std::string* message = nullptr) const;

private:
    void Run();

    std::string appId_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false;
    std::string want_;          // activity to show ("" none)
    Status status_ = Status::Idle;
    std::string message_;
    std::thread thread_;
};
