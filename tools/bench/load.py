#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The load generator of the benchmark: a fixed list of requests from a fixed number of clients.

    python3 tools/bench/load.py <plan.json> <result.json>

The plan:

    port      the server's, on 127.0.0.1.
    clients   how many clients there are. Each has one connection, sends a request when the answer
              to the one before has ended, and takes the next script when its own is done.
    stagger   seconds over which the clients begin, evenly; 0 unless given.
    scripts   lists of requests {"method", "path", "headers", "body", "last"?}, each done in order
              by one client. `last` is a text only the last event of a streamed answer holds.
    repeat    how often each script is done over; 1 unless given.
    keep      whether the results hold the bodies.
    quick_ack whether the clients acknowledge every packet at once, which only Linux offers.

The result has `began` and `ended`, `cpu`, the seconds of processor time in between, and for each
script a list of answers {"status", "sent", "first", "last", "end", "events", "body"?}. Times are
seconds of this machine's monotonic clock: `first` the first event of a streamed answer, `last` the
one that holds the text, null when there was none, and `end` the end of the body. `events` counts
the HTTP chunks of the body.
"""

import asyncio
import functools
import json
import socket
import sys
import time
from collections import deque
from pathlib import Path


class Client(asyncio.Protocol):
    """One connection, one request at a time."""

    def __init__(self, quick_ack: bool = False) -> None:
        self.quick_ack = quick_ack
        self.buffer = b""
        self.done: asyncio.Future | None = None

    def connection_made(self, transport) -> None:
        self.transport = transport

    def connection_lost(self, error) -> None:
        if self.done and not self.done.done():
            self.done.set_exception(ConnectionError(f"the server hung up: {error}"))

    def acknowledge(self) -> None:
        # The kernel goes back to delaying them by itself, so this is said again and again.
        if self.quick_ack:
            sock = self.transport.get_extra_info("socket")
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_QUICKACK, 1)

    def send(self, request: bytes, last: bytes, keep: bool) -> asyncio.Future:
        self.done = asyncio.get_running_loop().create_future()
        self.last = last
        self.kept = bytearray() if keep else None
        self.left: int | None = None  # Bytes to come of a body with a length.
        self.in_body = False
        self.answer = {"status": 0, "first": None, "last": None, "events": 0}
        self.answer["sent"] = time.monotonic()
        self.transport.write(request)
        self.acknowledge()
        return self.done

    def data_received(self, data: bytes) -> None:
        now = time.monotonic()
        self.acknowledge()
        data = self.buffer + data
        if not self.in_body:
            end = data.find(b"\r\n\r\n")
            if end < 0:
                self.buffer = data
                return
            self.read_head(data[:end])
            data = data[end + 4 :]
        if self.left is None:
            self.read_chunks(data, now)
        else:
            self.left -= len(data)
            if self.kept is not None:
                self.kept += data
            if self.left <= 0:
                self.finish(now)

    def read_head(self, head: bytes) -> None:
        self.in_body = True
        self.buffer = b""
        lines = head.lower().split(b"\r\n")
        self.answer["status"] = int(lines[0].split(b" ")[1])
        for line in lines[1:]:
            name, _, value = line.partition(b":")
            if name == b"content-length":
                self.left = int(value)

    def read_chunks(self, data: bytes, now: float) -> None:
        at = 0
        while (line := data.find(b"\r\n", at)) >= 0:
            size = int(data[at:line], 16)
            end = line + 2 + size + 2
            if len(data) < end:
                break
            if size == 0:
                self.finish(now)
                return
            self.answer["events"] += 1
            if self.answer["first"] is None:
                self.answer["first"] = now
            if self.last and data.find(self.last, line, end) >= 0:
                self.answer["last"] = now
            if self.kept is not None:
                self.kept += data[line + 2 : end - 2]
            at = end
        self.buffer = data[at:]

    def finish(self, now: float) -> None:
        self.buffer = b""
        self.answer["end"] = now
        if self.kept is not None:
            self.answer["body"] = self.kept.decode()
        self.done.set_result(self.answer)


def encode(request: dict) -> bytes:
    body = request.get("body", "").encode()
    lines = [f"{request['method']} {request['path']} HTTP/1.1", "host: 127.0.0.1"]
    lines += [f"{name}: {value}" for name, value in request.get("headers", {}).items()]
    lines.append(f"content-length: {len(body)}")
    return "\r\n".join(lines).encode() + b"\r\n\r\n" + body


async def run(plan: dict) -> dict:
    loop = asyncio.get_running_loop()
    keep = plan.get("keep", False)
    scripts = [
        [(encode(request), request.get("last", "").encode()) for request in script]
        for script in plan["scripts"]
    ]
    client = functools.partial(Client, plan.get("quick_ack", False))
    answers: list[list[dict]] = [[] for _ in scripts]
    waiting = deque(range(len(scripts)))
    clients = [
        (await loop.create_connection(client, "127.0.0.1", plan["port"]))[1]
        for _ in range(plan["clients"])
    ]

    async def work(index: int, client: Client) -> None:
        await asyncio.sleep(plan.get("stagger", 0) * index / len(clients))
        while waiting:
            script = waiting.popleft()
            for request, last in scripts[script] * plan.get("repeat", 1):
                answers[script].append(await client.send(request, last, keep))

    began, cpu = time.monotonic(), time.process_time()
    await asyncio.gather(*(work(index, client) for index, client in enumerate(clients)))
    ended, cpu = time.monotonic(), time.process_time() - cpu
    for client in clients:
        client.transport.close()
    return {"began": began, "ended": ended, "cpu": cpu, "scripts": answers}


def main() -> None:
    plan, result = map(Path, sys.argv[1:])
    result.write_text(json.dumps(asyncio.run(run(json.loads(plan.read_text("utf-8"))))), "utf-8")


if __name__ == "__main__":
    main()
