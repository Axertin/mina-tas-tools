#include "telemetry.hpp"

#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <cerrno>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "log.hpp"

namespace tas::telemetry
{
namespace
{

// One port. The game cannot run twice on one Steam account.
constexpr std::uint16_t kPort = 27777;

#if defined(_WIN32)
using sock_t = SOCKET;
constexpr sock_t kNoSock = INVALID_SOCKET;
int sock_error()
{
    return WSAGetLastError();
}
bool would_block(int err)
{
    return err == WSAEWOULDBLOCK;
}
void close_sock(sock_t s)
{
    closesocket(s);
}
void set_nonblocking(sock_t s)
{
    u_long mode = 1;
    ioctlsocket(s, FIONBIO, &mode);
}
#else
using sock_t = int;
constexpr sock_t kNoSock = -1;
int sock_error()
{
    return errno;
}
bool would_block(int err)
{
    return err == EAGAIN || err == EWOULDBLOCK;
}
void close_sock(sock_t s)
{
    ::close(s);
}
void set_nonblocking(sock_t s)
{
    const int flags = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, flags | O_NONBLOCK);
}
#endif

int sock_send(sock_t s, const char *buf, int len)
{
#if defined(_WIN32)
    return ::send(s, buf, len, 0);
#else
    // Without MSG_NOSIGNAL a client that has gone away kills the game with SIGPIPE.
    return static_cast<int>(::send(s, buf, static_cast<std::size_t>(len), MSG_NOSIGNAL));
#endif
}

int sock_recv(sock_t s, char *buf, int len)
{
#if defined(_WIN32)
    return recv(s, buf, len, 0);
#else
    return static_cast<int>(recv(s, buf, static_cast<std::size_t>(len), 0));
#endif
}

constexpr std::size_t kMaxClients = 4;
constexpr std::size_t kMaxQueued = 4096;
// A client whose buffer stays full this long is dropped.
constexpr int kStallMs = 2000;

struct Client
{
    sock_t sock = kNoSock;
    int id = 0;
    bool watch = false;
    std::string in;
};

struct Outbound
{
    int client;
    std::string text;
    int watch = 0; // not a line: 1 turns tick records on for `client`, -1 turns them off
};

// Shared by the game thread and the socket thread. Heap allocated and never freed: the
// socket thread is detached and outlives static destructors.
struct Shared
{
    std::mutex mu; // held only for a queue push or pop
    std::deque<Line> in;
    std::deque<Outbound> out;
    std::string hello;
};
Shared &g = *new Shared;
// Clients that asked for tick records. Written by the socket thread, which owns each client's
// flag.
std::atomic<int> g_watch_count{0};
std::atomic<std::uint32_t> g_dropped{0};

// Why the last send_all or read_lines failed. Used by the socket thread only.
std::string g_why;

// False when the client is gone or stalled.
bool send_all(sock_t s, const std::string &text)
{
    int sent = 0, stalled = 0;
    const int n = static_cast<int>(text.size());
    while (sent < n)
    {
        const int w = sock_send(s, text.data() + sent, n - sent);
        const int err = (w < 0) ? sock_error() : 0;
        if (w > 0)
        {
            sent += w;
            stalled = 0;
        }
        else if (w < 0 && would_block(err) && ++stalled < kStallMs)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        else
        {
            g_why = (w < 0 && would_block(err)) ? "it stopped reading" : "send failed with error " + std::to_string(err);
            return false;
        }
    }
    return true;
}

void drop(Client &c)
{
    close_sock(c.sock);
    if (c.watch)
        g_watch_count.fetch_sub(1, std::memory_order_relaxed);
    tas::logf(tas::Level::Info, "telemetry: client %d went away: %s", c.id, g_why.c_str());
    c = Client{};
}

// False when the client has closed.
bool read_lines(Client &c)
{
    char rb[512];
    for (;;)
    {
        const int got = sock_recv(c.sock, rb, static_cast<int>(sizeof(rb)));
        if (got == 0)
        {
            g_why = "it closed the connection";
            return false;
        }
        if (got < 0)
        {
            const int err = sock_error();
            if (would_block(err))
                return true;
            g_why = "recv failed with error " + std::to_string(err);
            return false;
        }
        for (int i = 0; i < got; ++i)
        {
            if (rb[i] != '\n' && rb[i] != '\r')
            {
                if (c.in.size() < 1024)
                    c.in.push_back(rb[i]);
                continue;
            }
            if (!c.in.empty())
            {
                const std::lock_guard<std::mutex> lock(g.mu);
                if (g.in.size() < kMaxQueued)
                    g.in.push_back(Line{c.id, c.in});
            }
            c.in.clear();
        }
    }
}

void thread_main()
{
    const sock_t listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == kNoSock)
    {
        tas::logf(tas::Level::Error, "telemetry: could not create a socket, no external interface this session");
        return;
    }
    int yes = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&yes), sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(kPort);
    // Loopback only. Nothing here is authenticated.
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (bind(listener, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0 || listen(listener, 4) != 0)
    {
        tas::logf(tas::Level::Error, "telemetry: port %u is not available, so no external interface this session", kPort);
        close_sock(listener);
        return;
    }
    set_nonblocking(listener);
    tas::logf(tas::Level::Info, "telemetry: listening on 127.0.0.1:%u", kPort);

    Client clients[kMaxClients];
    int next_id = 1;
    for (;;)
    {
        const sock_t fresh = accept(listener, nullptr, nullptr);
        if (fresh != kNoSock)
        {
            Client *slot = nullptr;
            for (Client &c : clients)
                if (c.sock == kNoSock && slot == nullptr)
                    slot = &c;
            if (slot == nullptr)
            {
                close_sock(fresh);
            }
            else
            {
                slot->sock = fresh;
                slot->id = next_id++;
                set_nonblocking(fresh);
                int one = 1;
                setsockopt(fresh, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&one), sizeof(one));
                std::string hello;
                {
                    const std::lock_guard<std::mutex> lock(g.mu);
                    hello = g.hello;
                }
                tas::logf(tas::Level::Info, "telemetry: client %d connected", slot->id);
                if (!send_all(fresh, hello))
                    drop(*slot);
            }
        }

        bool any = false;
        for (Client &c : clients)
        {
            if (c.sock == kNoSock)
                continue;
            any = true;
            if (!read_lines(c))
                drop(c);
        }

        std::deque<Outbound> out;
        {
            const std::lock_guard<std::mutex> lock(g.mu);
            out.swap(g.out);
        }
        for (const Outbound &o : out)
            for (Client &c : clients)
            {
                if (c.sock == kNoSock)
                    continue;
                if (o.watch != 0)
                {
                    // A client that left before its `watch` was applied matches nothing here.
                    if (o.client == c.id && c.watch != (o.watch > 0))
                    {
                        c.watch = o.watch > 0;
                        g_watch_count.fetch_add(o.watch, std::memory_order_relaxed);
                    }
                }
                else if ((o.client == kEveryone || o.client == c.id || (o.client == kWatchers && c.watch)) && !send_all(c.sock, o.text))
                    drop(c);
            }

        std::this_thread::sleep_for(std::chrono::milliseconds(any ? 1 : 20));
    }
}

} // namespace

void init()
{
#if defined(_WIN32)
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
    {
        tas::logf(tas::Level::Error, "telemetry: winsock would not start, no external interface this session");
        return;
    }
#endif
    // Detached: the mod ABI has no teardown hook to join it from.
    std::thread(thread_main).detach();
}

bool poll(Line &out)
{
    const std::lock_guard<std::mutex> lock(g.mu);
    if (g.in.empty())
        return false;
    out = std::move(g.in.front());
    g.in.pop_front();
    return true;
}

void send(int client, std::string text)
{
    text.push_back('\n');
    const std::lock_guard<std::mutex> lock(g.mu);
    // A reader this far behind loses tick records, never replies or events.
    if (client == kWatchers && g.out.size() >= kMaxQueued)
    {
        g_dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    g.out.push_back(Outbound{client, std::move(text)});
}

void set_watch(int client, bool on)
{
    const std::lock_guard<std::mutex> lock(g.mu);
    g.out.push_back(Outbound{client, {}, on ? 1 : -1});
}

bool watched()
{
    return g_watch_count.load(std::memory_order_relaxed) > 0;
}

std::uint32_t dropped()
{
    return g_dropped.load(std::memory_order_relaxed);
}

void set_hello(std::string text)
{
    text.push_back('\n');
    const std::lock_guard<std::mutex> lock(g.mu);
    g.hello = std::move(text);
}

} // namespace tas::telemetry
