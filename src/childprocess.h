#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// A program run in the background, without a window; what it prints (stdout and stderr) comes back
// line by line. The callbacks run on its reader thread.
class ChildProcess {
public:
    ~ChildProcess();
    // args are quoted here; none of them may contain a double quote.
    bool Start(const std::string& exe, const std::vector<std::string>& args,
               std::function<void(const std::string&)> onLine, std::function<void(int)> onExit);
    void Kill();          // ends it; onExit is not called after this
    bool Running() const { return running_; }

private:
    void Read(void* pipe);

    std::thread reader_;
    std::mutex mu_;
    void* process_ = nullptr;
    std::atomic<bool> running_{false};
    std::atomic<bool> killed_{false};
    std::function<void(const std::string&)> onLine_;
    std::function<void(int)> onExit_;
};
