#!/usr/bin/env python3
"""Command-line client for the mod's socket (docs/protocol.md).

    tools/tasctl.py status                  send one command, print its reply
    tools/tasctl.py -w seek tick 900        also print the stopped event that follows
    tools/tasctl.py -w seek label start     the same, to a label
    tools/tasctl.py wait [reason]           print the next stopped event
    tools/tasctl.py event <name>            print the next event of that name
    tools/tasctl.py -t 120 -w restart       timeout in seconds, default 60

Output is one JSON object per line, as the mod sent it.

Exit status: 0 ok, 1 error reply, 2 cannot connect or connection closed, 3 timeout,
4 stopped for a reason other than the one asked for.

Use -w to act and wait on one connection. A stop between two invocations is missed.
"""

import json
import socket
import sys
import time

HOST, PORT = "127.0.0.1", 27777
PROTOCOL = 2


class Timeout(Exception):
    pass


class Closed(Exception):
    pass


class Conn:
    def __init__(self, deadline):
        self.deadline = deadline
        self.sock = socket.create_connection((HOST, PORT), timeout=5)
        self.buf = b""
        hello = self.read()
        if hello.get("event") != "hello" or hello.get("protocol") != PROTOCOL:
            raise Closed(f"expected a hello for protocol {PROTOCOL}, got {hello}")

    def read(self):
        """The next line, parsed. The text stays in self.raw."""
        while b"\n" not in self.buf:
            left = self.deadline - time.monotonic()
            if left <= 0:
                raise Timeout()
            self.sock.settimeout(left)
            try:
                chunk = self.sock.recv(65536)
            except socket.timeout:
                raise Timeout()
            if not chunk:
                raise Closed("the mod closed the connection")
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        self.raw = line.decode()
        return json.loads(self.raw)

    def command(self, text):
        """Sends one command and returns its reply, skipping events."""
        self.sock.sendall(text.encode() + b"\n")
        while True:
            obj = self.read()
            if "ok" in obj or "error" in obj:
                return obj

    def event(self, name):
        while True:
            obj = self.read()
            if obj.get("event") == name:
                return obj


def main():
    args = sys.argv[1:]
    wait = False
    timeout = 60.0
    while args and args[0] in ("-w", "-t"):
        if args[0] == "-w":
            wait = True
            args = args[1:]
        else:
            timeout = float(args[1])
            args = args[2:]
    if not args or args[0] in ("-h", "--help"):
        print(__doc__)
        return 2

    want = None
    try:
        conn = Conn(time.monotonic() + timeout)
        if args[0] == "wait":
            want = args[1] if len(args) > 1 else None
            wait = True
        elif args[0] == "event" and len(args) == 2:
            conn.event(args[1])
            print(conn.raw, flush=True)
            return 0
        else:
            reply = conn.command(" ".join(args))
            print(conn.raw, flush=True)
            if "error" in reply:
                return 1
        if wait:
            stop = conn.event("stopped")
            print(conn.raw, flush=True)
            if want is not None and not stop.get("reason", "").startswith(want):
                return 4
    except Timeout:
        print(f"tasctl: nothing after {timeout:g} seconds", file=sys.stderr)
        return 3
    except (OSError, Closed, ValueError) as e:
        print(f"tasctl: {e}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
