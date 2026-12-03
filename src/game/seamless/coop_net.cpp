// The co-op's socket side. Upstream it was Win32 only (winsock); here it is the
// port's three hosts: Win32 and POSIX sockets for the native build, and the
// browser build, which has no UDP at all - there every peer is a relay peer
// (Peer::online, coop_online.cpp) and these sockets never open.
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#elif !defined(BLACK_WEB_MULTIPLAYER)
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#endif

#include "app/app.h"
#include "core/log.h"
#include "game/seamless/coop_net.h"
#include "game/seamless/coop_online.h"

namespace coop::net {

namespace {

#if defined(BLACK_WEB_MULTIPLAYER)
// no sockets in the browser
#elif defined(_WIN32)
using Socket = SOCKET;
const Socket kNone = INVALID_SOCKET;
constexpr DWORD kUdpConnReset = 0x9800000C;  // SIO_UDP_CONNRESET: a port unreachable must not fail the next recv
using socklen_t = int;
bool g_wsa = false;
bool Startup() {
    if (g_wsa) return true;
    WSADATA wsa;
    g_wsa = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    if (!g_wsa) LOGE("coop: WSAStartup failed");
    return g_wsa;
}
void CloseSocket(Socket s) { ::closesocket(s); }
bool WouldBlock() { return WSAGetLastError() == WSAEWOULDBLOCK; }
int LastError() { return WSAGetLastError(); }
void NonBlocking(Socket s) {
    u_long on = 1;
    ::ioctlsocket(s, FIONBIO, &on);
    BOOL off = FALSE;
    DWORD bytes = 0;
    WSAIoctl(s, kUdpConnReset, &off, sizeof off, nullptr, 0, &bytes, nullptr, nullptr);
}
#else
using Socket = int;
constexpr Socket kNone = -1;
bool Startup() { return true; }
void CloseSocket(Socket s) { ::close(s); }
bool WouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK; }
int LastError() { return errno; }
void NonBlocking(Socket s) { ::fcntl(s, F_SETFL, ::fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
#endif

#if !defined(BLACK_WEB_MULTIPLAYER)
Socket g_socket = kNone;
Socket g_control = kNone;

Socket OpenUdp(uint32_t address, uint16_t port, bool broadcast) {
    if (!Startup()) return kNone;
    Socket s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kNone) {
        LOGE("coop: socket failed (%d)", LastError());
        return kNone;
    }
    NonBlocking(s);
    int on = 1;
    if (broadcast) setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof on);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(address);
    if (::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        LOGE("coop: bind of UDP %u failed (%d)", port, LastError());
        CloseSocket(s);
        return kNone;
    }
    return s;
}

int ReceiveOn(Socket s, Peer& from, void* p, int n) {
    if (s == kNone) return -1;
    sockaddr_in a{};
    socklen_t len = sizeof a;
    const auto r = ::recvfrom(s, static_cast<char*>(p), n, 0, reinterpret_cast<sockaddr*>(&a), &len);
    if (r < 0) return WouldBlock() ? -1 : 0;  // a datagram too big and the like: lost
    from = {a.sin_addr.s_addr, ntohs(a.sin_port)};
    return int(r);
}

bool SendOn(Socket s, const Peer& to, const void* p, int n) {
    if (s == kNone) return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(to.port);
    a.sin_addr.s_addr = to.addr;
    return ::sendto(s, static_cast<const char*>(p), n, 0, reinterpret_cast<sockaddr*>(&a), sizeof a) == n;
}
#endif

// The process's command line, once.
const std::vector<std::string>& Arguments() {
    static const std::vector<std::string> args = [] {
        std::vector<std::string> out;
#if defined(_WIN32)
        const wchar_t* cmd = GetCommandLineW();
        std::wstring w(cmd ? cmd : L"");
        std::string word;
        for (wchar_t c : w) {
            if (c == L' ') {
                if (!word.empty()) out.push_back(word);
                word.clear();
            } else {
                word += char(c);
            }
        }
        if (!word.empty()) out.push_back(word);
#elif !defined(BLACK_WEB_MULTIPLAYER)
        std::ifstream file("/proc/self/cmdline", std::ios::binary);
        for (std::string word; std::getline(file, word, '\0');) out.push_back(word);
#endif
        return out;
    }();
    return args;
}

}  // namespace

bool Open(uint16_t port) {
    Close();
#if defined(BLACK_WEB_MULTIPLAYER)
    (void)port;
    LOGE("coop: the browser has no UDP; a co-op room goes through the relay");
    return false;
#else
    g_socket = OpenUdp(INADDR_ANY, port, true);
    return g_socket != kNone;
#endif
}

void Close() {
    online::Stop();
#if !defined(BLACK_WEB_MULTIPLAYER)
    if (g_socket != kNone) CloseSocket(g_socket);
    g_socket = kNone;
#endif
}

std::string HostName() {
#if defined(BLACK_WEB_MULTIPLAYER)
    return "BLACK host";
#else
    char name[64]{};
    return gethostname(name, sizeof name - 1) == 0 ? name : "BLACK host";
#endif
}

uint32_t Resolve(const std::string& host) {
#if defined(BLACK_WEB_MULTIPLAYER)
    (void)host;
    return 0;
#else
    size_t from = host.find_first_not_of(" \t");
    size_t to = host.find_last_not_of(" \t");
    if (from == std::string::npos || !Startup()) return 0;
    std::string name = host.substr(from, to - from + 1);
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* found = nullptr;
    if (getaddrinfo(name.c_str(), nullptr, &hints, &found) != 0 || !found) return 0;
    uint32_t addr = reinterpret_cast<sockaddr_in*>(found->ai_addr)->sin_addr.s_addr;
    freeaddrinfo(found);
    return addr;
#endif
}

bool Send(const Peer& to, const void* p, int n) {
    if (to.online) return online::Send(to.online, p, n);
#if defined(BLACK_WEB_MULTIPLAYER)
    return false;
#else
    return SendOn(g_socket, to, p, n);
#endif
}

int Receive(Peer& from, void* p, int n) {
    if (online::Active()) return online::Receive(from, p, n);
#if defined(BLACK_WEB_MULTIPLAYER)
    return -1;
#else
    return ReceiveOn(g_socket, from, p, n);
#endif
}

std::string Text(const Peer& p) {
    if (p.online) return online::PeerName(p.online);
    char text[24];
    const uint8_t* b = reinterpret_cast<const uint8_t*>(&p.addr);
    std::snprintf(text, sizeof text, "%u.%u.%u.%u:%u", b[0], b[1], b[2], b[3], unsigned(p.port));
    return text;
}

bool Arg(const char* name, std::string& value) {
    const auto& args = Arguments();
    const std::string n = name;
    for (size_t i = 1; i < args.size(); i++) {
        const std::string& a = args[i];
        if (a == n) {  // --name value
            value.clear();
            if (i + 1 < args.size() && !args[i + 1].empty() && args[i + 1][0] != '-') value = args[i + 1];
            return true;
        }
        if (a.size() > n.size() && a.compare(0, n.size(), n) == 0 && a[n.size()] == '=') {  // --name=value
            value = a.substr(n.size() + 1);
            return true;
        }
    }
    return false;
}

bool Foreground() {
#if defined(_WIN32) && defined(XBE_WIN32_HOST)
    return GetForegroundWindow() == static_cast<HWND>(app::Window());
#else
    return true;  // SDL and the browser: the focus pause of the port has it
#endif
}

bool OpenControl(uint16_t port) {
#if defined(BLACK_WEB_MULTIPLAYER)
    (void)port;
    return false;
#else
    g_control = OpenUdp(INADDR_LOOPBACK, port, false);
    return g_control != kNone;
#endif
}

int ReceiveControl(Peer& from, void* p, int n) {
#if defined(BLACK_WEB_MULTIPLAYER)
    (void)from, (void)p, (void)n;
    return -1;
#else
    return ReceiveOn(g_control, from, p, n);
#endif
}

bool SendControl(const Peer& to, const void* p, int n) {
#if defined(BLACK_WEB_MULTIPLAYER)
    (void)to, (void)p, (void)n;
    return false;
#else
    return SendOn(g_control, to, p, n);
#endif
}

}  // namespace coop::net
