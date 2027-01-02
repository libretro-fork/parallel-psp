#!/usr/bin/env python3
"""An ad hoc relay (aemu_postoffice) for link.sh, on this machine's port 27313, and
the server that consoles find each other by, on port 27312: the core's own one
takes only one console from each address.

The relay knows PDP sockets, and PTP ones that listen, connect and accept. A connection
that is accepted is greeted after --slow seconds: a core that waited for it
would stand still that long.
"""

import argparse
import heapq
import selectors
import socket
import struct
import time

HELLO = struct.Struct("<i6s2xH6s2xH")
DATAGRAM = struct.Struct("<6s2xHI")
GREETING = struct.Struct("<6s2xH")
PDP, LISTEN, CONNECT, ACCEPT = range(4)
# What a console tells the server: nothing new, login, connect, disconnect, scan
CTL_SIZES = {0: 1, 1: 144, 2: 9, 3: 1, 4: 1}
CTL = 4


def listener(port):
    sock = socket.create_server(("127.0.0.1", port), backlog=64)
    sock.setblocking(False)
    return sock


class Client:
    def __init__(self, sock):
        self.sock = sock
        self.data = b""
        self.out = b""
        self.kind = None
        self.me = self.peer = None
        self.other = None
        self.group = None


class Relay:
    def __init__(self, slow):
        self.slow = slow
        self.poll = selectors.DefaultSelector()
        self.server = listener(27313)
        self.ctl = listener(27312)
        self.poll.register(self.server, selectors.EVENT_READ)
        self.poll.register(self.ctl, selectors.EVENT_READ)
        self.clients = []
        self.later = []

    def find(self, kind, me, peer=None):
        for c in self.clients:
            if c.kind == kind and c.me == me and (peer is None or (c.peer == peer and not c.other)):
                return c
        return None

    def send(self, c, data):
        c.out += data
        self.flush(c)

    def flush(self, c):
        try:
            while c.out:
                c.out = c.out[c.sock.send(c.out):]
        except BlockingIOError:
            pass
        except OSError:
            self.drop(c)
            return
        self.poll.modify(c.sock, selectors.EVENT_READ | (selectors.EVENT_WRITE if c.out else 0), c)

    def drop(self, c):
        if c not in self.clients:
            return
        self.clients.remove(c)
        self.poll.unregister(c.sock)
        c.sock.close()
        if c.other:
            self.drop(c.other)
        if c.group:
            self.leave(c)

    # The server

    def members(self, group):
        return [c for c in self.clients if c.kind == CTL and c.group == group]

    def leave(self, c):
        group, c.group = c.group, None
        for other in self.members(group):
            self.send(other, b"\3" + c.peer)

    def control(self, c):
        while c.data and len(c.data) >= CTL_SIZES[c.data[0]]:
            size = CTL_SIZES[c.data[0]]
            data, c.data = c.data[:size], c.data[size:]
            if data[0] == 1:
                # Its name, and an address of its own
                c.me, c.name = data[1:7], data[7:135]
                c.peer = bytes((10, 0, 0, c.me[5]))
            elif data[0] == 2:
                there = self.members(data[1:9])
                for other in there:
                    self.send(other, b"\2" + c.name + c.me + c.peer)
                    self.send(c, b"\2" + other.name + other.me + other.peer)
                c.group = data[1:9]
                self.send(c, b"\6" + (there[0] if there else c).me)
            elif data[0] == 3 and c.group:
                self.leave(c)
            elif data[0] == 4:
                for group in {o.group for o in self.clients if o.kind == CTL and o.group}:
                    self.send(c, b"\4" + group + self.members(group)[0].me)
                self.send(c, b"\5")

    # The relay

    def hello(self, c):
        c.kind, mac, port, peer, peer_port = HELLO.unpack(c.data[:HELLO.size])
        c.data = c.data[HELLO.size:]
        c.me, c.peer = (mac, port), (peer, peer_port)
        print("relay:", ("pdp", "listen", "connect", "accept")[c.kind], mac[5], port, peer[5], peer_port, flush=True)
        if c.kind == CONNECT:
            listener = self.find(LISTEN, c.peer)
            if listener:
                self.send(listener, GREETING.pack(*c.me))
            else:
                self.drop(c)
        elif c.kind == ACCEPT:
            other = self.find(CONNECT, c.peer, c.me)
            if not other:
                self.drop(c)
                return
            c.other, other.other = other, c
            heapq.heappush(self.later, (time.monotonic() + self.slow, id(c), c))

    def read(self, c):
        try:
            data = c.sock.recv(65536)
        except BlockingIOError:
            return
        except OSError:
            data = b""
        if not data:
            self.drop(c)
            return
        c.data += data
        if c.kind == CTL:
            self.control(c)
            return
        if c.kind is None:
            if len(c.data) < HELLO.size:
                return
            self.hello(c)
        if c.kind == PDP:
            while len(c.data) >= DATAGRAM.size:
                mac, port, size = DATAGRAM.unpack(c.data[:DATAGRAM.size])
                if len(c.data) < DATAGRAM.size + size:
                    break
                to = self.find(PDP, (mac, port))
                if to:
                    self.send(to, DATAGRAM.pack(*c.me, size) + c.data[DATAGRAM.size:DATAGRAM.size + size])
                c.data = c.data[DATAGRAM.size + size:]
        elif c.other and c.data:
            data, c.data = c.data, b""
            self.send(c.other, data)

    def run(self):
        print("relay: ready", flush=True)
        while True:
            wait = max(0, self.later[0][0] - time.monotonic()) if self.later else None
            for key, mask in self.poll.select(wait):
                if key.fileobj in (self.server, self.ctl):
                    sock, _ = key.fileobj.accept()
                    sock.setblocking(False)
                    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                    c = Client(sock)
                    c.kind = CTL if key.fileobj is self.ctl else None
                    self.clients.append(c)
                    self.poll.register(sock, selectors.EVENT_READ, c)
                    continue
                if mask & selectors.EVENT_WRITE and key.data in self.clients:
                    self.flush(key.data)
                if mask & selectors.EVENT_READ and key.data in self.clients:
                    self.read(key.data)
            while self.later and self.later[0][0] <= time.monotonic():
                c = heapq.heappop(self.later)[2]
                if c in self.clients and c.other:
                    self.send(c, GREETING.pack(*c.peer))
                    self.send(c.other, GREETING.pack(*c.me))


if __name__ == "__main__":
    args = argparse.ArgumentParser()
    args.add_argument("--slow", type=float, default=0)
    Relay(args.parse_args().slow).run()
