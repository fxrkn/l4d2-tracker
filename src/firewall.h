#pragma once
#include <string>

// "1.2.3.4:27015" or "1.2.3.4" -> "1.2.3.4"; empty if it isn't a plain IPv4 address.
std::string IpOnly(const std::string& address);

// Windows Firewall rules that stop this PC from reaching one IP ("L4D2 Tracker block <ip>").
// Each call runs netsh as administrator, so Windows asks for permission (UAC); it blocks until
// netsh has finished, so call it off the UI thread. Returns true if netsh succeeded.
bool FirewallBlockIp(const std::string& ip);
bool FirewallUnblockIp(const std::string& ip);
