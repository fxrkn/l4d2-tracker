#include "firewall.h"
#include "util.h"

#include <windows.h>
#include <shellapi.h>

std::string IpOnly(const std::string& address) {
    std::string ip = Trim(address.substr(0, address.find(':')));
    int dots = 0, digits = 0;
    for (char c : ip) {
        if (c == '.') {
            if (digits == 0) return {};
            ++dots;
            digits = 0;
        } else if (c >= '0' && c <= '9') {
            if (++digits > 3) return {};
        } else {
            return {};
        }
    }
    if (dots != 3 || digits == 0) return {};
    return ip;
}

// Runs a command line through cmd as administrator (one UAC prompt), hidden, and waits for it.
static bool RunElevated(const std::wstring& command) {
    std::wstring args = L"/c " + command;
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.lpVerb = L"runas";
    sei.lpFile = L"cmd.exe";
    sei.lpParameters = args.c_str();
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei) || !sei.hProcess) return false;   // includes "No" on the UAC prompt
    WaitForSingleObject(sei.hProcess, 20000);
    DWORD code = 1;
    GetExitCodeProcess(sei.hProcess, &code);
    CloseHandle(sei.hProcess);
    return code == 0;
}

static std::wstring RuleName(const std::string& ip) { return L"L4D2 Tracker block " + Widen(ip); }

bool FirewallBlockIp(const std::string& ip) {
    if (IpOnly(ip) != ip || ip.empty()) return false;   // only plain addresses reach the command line
    // Remove an older rule of the same name first so it isn't added twice.
    std::wstring name = RuleName(ip);
    return RunElevated(L"netsh advfirewall firewall delete rule name=\"" + name + L"\" >nul & "
                       L"netsh advfirewall firewall add rule name=\"" + name + L"\" dir=out action=block remoteip=" + Widen(ip));
}

bool FirewallUnblockIp(const std::string& ip) {
    if (IpOnly(ip) != ip || ip.empty()) return false;
    return RunElevated(L"netsh advfirewall firewall delete rule name=\"" + RuleName(ip) + L"\"");
}
