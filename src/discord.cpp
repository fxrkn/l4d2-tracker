// Discord's local RPC: a named pipe, frames of {int32 opcode, int32 length, JSON}.
//   0 handshake {"v":1,"client_id":...}  ->  1 {"evt":"READY"}  (or 2 close {"code","message"})
//   1 {"cmd":"SET_ACTIVITY","args":{"pid","activity"},"nonce"}
//   3 ping -> 4 pong with the same body
// The pipe is only opened while there is something to show; closing it takes the presence away.

#include "discord.h"

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <vector>

#include "json.hpp"
using json = nlohmann::json;

namespace {

enum Op : uint32_t { kHandshake = 0, kFrame = 1, kClose = 2, kPing = 3, kPong = 4 };

double Seconds() { return GetTickCount64() / 1000.0; }

bool WriteFrame(HANDLE pipe, uint32_t op, const std::string& body) {
    std::vector<char> buf(8 + body.size());
    uint32_t len = (uint32_t)body.size();
    memcpy(buf.data(), &op, 4);
    memcpy(buf.data() + 4, &len, 4);
    memcpy(buf.data() + 8, body.data(), body.size());
    DWORD written = 0;
    return WriteFile(pipe, buf.data(), (DWORD)buf.size(), &written, nullptr) && written == buf.size();
}

bool ReadExact(HANDLE pipe, char* out, DWORD n) {
    while (n > 0) {
        DWORD got = 0;
        if (!ReadFile(pipe, out, n, &got, nullptr) || got == 0) return false;
        out += got;
        n -= got;
    }
    return true;
}

// 1: a frame was read, 0: nothing waiting, -1: the pipe is gone (or sent nonsense)
int ReadFrame(HANDLE pipe, uint32_t& op, std::string& body) {
    DWORD avail = 0;
    if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr)) return -1;
    if (avail < 8) return 0;
    uint32_t header[2];
    if (!ReadExact(pipe, (char*)header, 8)) return -1;
    if (header[1] > (1u << 20)) return -1;
    op = header[0];
    body.assign(header[1], '\0');
    if (header[1] && !ReadExact(pipe, &body[0], header[1])) return -1;
    return 1;
}

std::string Field(const std::string& body, const char* outer, const char* inner = nullptr) {
    json j = json::parse(body, nullptr, false);
    if (!j.is_object() || !j.contains(outer)) return {};
    const json& v = inner ? (j[outer].is_object() && j[outer].contains(inner) ? j[outer][inner] : json()) : j[outer];
    return v.is_string() ? v.get<std::string>() : v.is_number() ? v.dump() : std::string();
}

} // namespace

DiscordPresence::DiscordPresence(std::string appId) : appId_(std::move(appId)) {
    thread_ = std::thread([this] { Run(); });
}

DiscordPresence::~DiscordPresence() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
}

void DiscordPresence::Set(const std::string& activityJson) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (want_ == activityJson) return;
        want_ = activityJson;
    }
    cv_.notify_all();
}

DiscordPresence::Status DiscordPresence::GetStatus(std::string* message) const {
    std::lock_guard<std::mutex> lk(mu_);
    if (message) *message = message_;
    return status_;
}

void DiscordPresence::Run() {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    std::string sent;          // what Discord shows now
    double nextTry = 0, nextSend = 0;
    int nonce = 0;
    auto setStatus = [&](Status s, const std::string& msg) {
        std::lock_guard<std::mutex> lk(mu_);
        status_ = s;
        message_ = msg;
    };
    auto disconnect = [&] {
        if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
        pipe = INVALID_HANDLE_VALUE;
        sent.clear();
    };
    auto stopping = [&] {
        std::lock_guard<std::mutex> lk(mu_);
        return stop_;
    };

    for (;;) {
        std::string want;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait_for(lk, std::chrono::milliseconds(250), [&] { return stop_; });
            if (stop_) break;
            want = want_;
        }
        double now = Seconds();

        if (pipe == INVALID_HANDLE_VALUE) {
            if (want.empty()) {
                setStatus(Status::Idle, "");
                continue;
            }
            if (now < nextTry) continue;
            setStatus(Status::Connecting, "");
            // The Discord app listens on discord-ipc-0, or the next free number when several run
            std::string refused;
            for (int i = 0; i < 10 && pipe == INVALID_HANDLE_VALUE && refused.empty(); ++i) {
                std::wstring name = L"\\\\.\\pipe\\discord-ipc-" + std::to_wstring(i);
                HANDLE h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                if (h == INVALID_HANDLE_VALUE) continue;
                bool ready = false;
                if (WriteFrame(h, kHandshake, json{{"v", 1}, {"client_id", appId_}}.dump())) {
                    double until = Seconds() + 5;
                    while (!ready && refused.empty() && Seconds() < until && !stopping()) {
                        uint32_t op;
                        std::string body;
                        int r = ReadFrame(h, op, body);
                        if (r < 0) break;
                        if (r == 0) { Sleep(50); continue; }
                        if (op == kFrame && Field(body, "evt") == "READY") ready = true;
                        else if (op == kClose) refused = Field(body, "message").empty() ? "closed" : Field(body, "message");
                        else if (op == kPing) WriteFrame(h, kPong, body);
                    }
                }
                if (ready) pipe = h;
                else CloseHandle(h);
            }
            if (pipe == INVALID_HANDLE_VALUE) {
                if (!refused.empty()) {
                    setStatus(Status::Refused, refused);
                    nextTry = now + 60;   // a wrong application id doesn't fix itself
                } else {
                    setStatus(Status::NotRunning, "");
                    nextTry = now + 10;
                }
                continue;
            }
            setStatus(Status::Connected, "");
        }

        // Nothing to show any more: closing the pipe takes the presence away
        if (want.empty()) {
            disconnect();
            setStatus(Status::Idle, "");
            continue;
        }

        // What Discord says: pings, errors about an activity, or that it closed
        bool gone = false;
        for (;;) {
            uint32_t op;
            std::string body;
            int r = ReadFrame(pipe, op, body);
            if (r == 0) break;
            if (r < 0 || op == kClose) { gone = true; break; }
            if (op == kPing) WriteFrame(pipe, kPong, body);
            else if (op == kFrame && Field(body, "evt") == "ERROR") setStatus(Status::Connected, Field(body, "data", "message"));
        }

        if (!gone && want != sent && now >= nextSend) {
            json activity = json::parse(want, nullptr, false);
            json msg = {{"cmd", "SET_ACTIVITY"},
                        {"args", {{"pid", (int)GetCurrentProcessId()}, {"activity", activity}}},
                        {"nonce", std::to_string(++nonce)}};
            if (WriteFrame(pipe, kFrame, msg.dump())) {
                sent = want;
                setStatus(Status::Connected, "");   // an error Discord gave was about the one before
                nextSend = now + 4;   // Discord allows about 5 changes in 20 s
            } else {
                gone = true;
            }
        }
        if (gone) {
            disconnect();
            setStatus(Status::NotRunning, "");
            nextTry = now + 5;
        }
    }
    disconnect();
}
