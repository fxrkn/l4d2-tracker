#include "childprocess.h"
#include "util.h"

#include <windows.h>

ChildProcess::~ChildProcess() { Kill(); }

bool ChildProcess::Start(const std::string& exe, const std::vector<std::string>& args,
                         std::function<void(const std::string&)> onLine, std::function<void(int)> onExit) {
    Kill();
    std::wstring cmd = L"\"" + Widen(exe) + L"\"";
    for (const std::string& a : args) {
        if (a.find('"') != std::string::npos) return false;
        // A trailing backslash would escape the closing quote
        std::string arg = a;
        size_t slashes = 0;
        while (slashes < arg.size() && arg[arg.size() - 1 - slashes] == '\\') ++slashes;
        arg.append(slashes, '\\');
        cmd += L" \"" + Widen(arg) + L"\"";
    }

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE outRead, outWrite;
    if (!CreatePipe(&outRead, &outWrite, &sa, 0)) return false;
    SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = outWrite;
    si.hStdError = outWrite;
    PROCESS_INFORMATION pi{};
    // Its own folder as the working folder
    std::wstring dir = Widen(exe.substr(0, exe.find_last_of("\\/")));
    BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi);
    CloseHandle(outWrite);
    if (!ok) {
        CloseHandle(outRead);
        return false;
    }
    CloseHandle(pi.hThread);
    {
        std::lock_guard<std::mutex> lk(mu_);
        process_ = pi.hProcess;
    }
    onLine_ = std::move(onLine);
    onExit_ = std::move(onExit);
    killed_ = false;
    running_ = true;
    reader_ = std::thread(&ChildProcess::Read, this, (void*)outRead);
    return true;
}

void ChildProcess::Read(void* pipe) {
    std::string pending;
    char buf[8192];
    DWORD n;
    auto line = [&](std::string s) {
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) s.pop_back();
        if (!killed_ && onLine_) onLine_(s);
    };
    while (ReadFile((HANDLE)pipe, buf, sizeof(buf), &n, nullptr) && n) {
        pending.append(buf, n);
        size_t nl;
        while ((nl = pending.find('\n')) != std::string::npos) {
            line(pending.substr(0, nl));
            pending.erase(0, nl + 1);
        }
        if (pending.size() > (1 << 20)) pending.clear();   // a "line" of a megabyte: not output we can use
    }
    if (!pending.empty()) line(pending);
    CloseHandle((HANDLE)pipe);
    DWORD code = 1;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (process_) {
            WaitForSingleObject((HANDLE)process_, 5000);
            GetExitCodeProcess((HANDLE)process_, &code);
        }
    }
    running_ = false;
    if (!killed_ && onExit_) onExit_((int)code);
}

void ChildProcess::Kill() {
    killed_ = true;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (process_) TerminateProcess((HANDLE)process_, 1);   // its pipe closes, so the reader ends
    }
    if (reader_.joinable()) reader_.join();
    std::lock_guard<std::mutex> lk(mu_);
    if (process_) CloseHandle((HANDLE)process_);
    process_ = nullptr;
    running_ = false;
}
