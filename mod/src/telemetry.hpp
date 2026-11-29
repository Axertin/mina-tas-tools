#pragma once

#include <cstdint>
#include <string>

// A loopback socket carrying text lines both ways. It does not interpret them: the transport
// reads commands and writes replies and events. docs/protocol.md describes the lines.
namespace tas::telemetry
{

// Targets for send() besides a client id.
constexpr int kEveryone = -1;
constexpr int kWatchers = -2; // clients that sent `watch on`

struct Line
{
    int client = 0;
    std::string text;
};

// Binds 127.0.0.1:27777 and starts the socket thread.
void init();

// The next line a client sent. False when there is none.
bool poll(Line &out);

// Queues one line, without its newline, for a client or a group of them.
void send(int client, std::string text);

void set_watch(int client, bool on);
// True when any client has asked for tick records.
bool watched();
// Tick records lost to a reader that fell behind.
std::uint32_t dropped();

// The line sent to every client on connecting.
void set_hello(std::string text);

} // namespace tas::telemetry
