#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The model provider of the benchmark: the answers of tools/fake-provider with `--turn`, from one
event loop, so that it costs little beside the server it answers.

    python3 tools/bench/provider.py [--keep <file>]

It listens on a port of 127.0.0.1 the kernel picks and prints it. The text a call gets depends on
the call alone. What differs from the fake provider:

- A streamed reply always has CHUNKS chunks. `POST /pace?ms=<n>` sets the time between two of them
  for the streams that begin after it; 0, the start, sends a whole reply in one write.
- An affinity verdict is chosen by the turn's mark in the call, `(<session>.<turn>)`, and not by the
  affinity it tells of, which changes with the minute: the turns of every round do the same work.
- An embedding is one of 1,024 worked out at the start, chosen by the text.
- Every call has a generation id of its own.
- Calls are counted, not logged: `GET /stats` answers `{"calls": {<kind>: <n>}, "active": <n>}`.

`--keep` writes the first KEPT calls to a file, one JSON object `{"path", "body"}` a line.
"""

import argparse
import asyncio
import collections
import hashlib
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "fake-provider"))

import fake_provider  # noqa: E402

CHUNKS = 40
CHUNK_CODE_POINTS = 4
VECTORS = 1024
KEPT = 2000
MARK = re.compile(r"\([0-9]+\.[0-9]+\)")
DONE = b"data: [DONE]\n\n"


def chunked(data: bytes) -> bytes:
    return b"%x\r\n%s\r\n" % (len(data), data)


def reply_pieces(digest: bytes) -> list[str]:
    """CHUNKS pieces of the fake provider's sentences, from a sentence on that `digest` picks."""
    sentences = fake_provider.REPLY_SENTENCES
    first = digest[0] % len(sentences)
    text = "\n".join(sentences[first:] + sentences[:first])
    size = CHUNK_CODE_POINTS
    return [text[i * size : (i + 1) * size] for i in range(CHUNKS)]


def stream_events(request: dict, generation_id: str) -> list[bytes]:
    """The events of a streamed reply; the last holds usage and the end."""
    messages = request["messages"]
    said = [m for m in messages if m["role"] != "system"]
    pieces = reply_pieces(hashlib.sha256(fake_provider.compact(said[-1:])).digest())
    head = {"id": generation_id, "model": request.get("model")}
    events = [
        fake_provider.sse(head | {"choices": [{"delta": {"content": piece}}]}) for piece in pieces
    ]
    prompt = sum(len(fake_provider.content_text(m.get("content"))) for m in said)
    completion = CHUNKS * CHUNK_CODE_POINTS
    usage = {
        "prompt_tokens": prompt,
        "completion_tokens": completion,
        "total_tokens": prompt + completion,
        "cost": (3 * prompt + 7 * completion) / 1e7,
        "prompt_tokens_details": {"cached_tokens": 0},
    }
    last = head | {"choices": [{"delta": {}, "finish_reason": "stop"}], "usage": usage}
    return [*events, fake_provider.sse(last) + DONE]


def kind_of(request: dict) -> str:
    """What a chat call that is not streamed is for, as `fake_provider.turn_answer` tells."""
    system = "\n".join(
        fake_provider.content_text(m.get("content"))
        for m in request["messages"]
        if m["role"] == "system"
    )
    if '"patience"' in system and '"grade"' in system:
        return "evaluation"
    return "summary" if '"clause"' in system else "other"


def judged(request: dict) -> dict:
    """An evaluation call with the last mark in it as all that was said."""
    system = [m for m in request["messages"] if m["role"] == "system"]
    said = "".join(
        fake_provider.content_text(m.get("content"))
        for m in request["messages"]
        if m["role"] != "system"
    )
    marks = MARK.findall(said)
    return {"messages": [*system, {"role": "user", "content": marks[-1] if marks else said}]}


class Provider:
    def __init__(self, keep) -> None:
        self.calls: collections.Counter[str] = collections.Counter()
        self.active = 0
        self.interval = 0.0
        self.keep = keep
        self.kept = 0
        self.vectors = [
            json.dumps(
                fake_provider.embedding(str(i), fake_provider.DEFAULT_DIMENSION),
                separators=(",", ":"),
            ).encode()
            for i in range(VECTORS)
        ]

    def embeddings(self, request: dict) -> bytes:
        texts = request["input"] if isinstance(request["input"], list) else [request["input"]]
        rows = []
        for index, text in enumerate(texts):
            digest = hashlib.sha256(text.encode()).digest()
            vector = self.vectors[int.from_bytes(digest[:4], "big") % VECTORS]
            rows.append(b'{"object":"embedding","embedding":%s,"index":%d}' % (vector, index))
        return b'{"object":"list","data":[%s],"model":%s,"usage":{"total_tokens":%d}}' % (
            b",".join(rows),
            json.dumps(request.get("model")).encode(),
            sum(map(len, texts)),
        )


class Connection(asyncio.Protocol):
    """One client connection: requests with a length, one after the other."""

    def __init__(self, provider: Provider) -> None:
        self.provider = provider
        self.buffer = bytearray()
        self.streaming = False

    def connection_made(self, transport) -> None:
        self.transport = transport

    def connection_lost(self, error) -> None:
        if self.streaming:
            self.streaming = False
            self.provider.active -= 1

    def data_received(self, data: bytes) -> None:
        self.buffer += data
        self.serve()

    def serve(self) -> None:
        while not self.streaming and (end := self.buffer.find(b"\r\n\r\n")) >= 0:
            head = bytes(self.buffer[:end]).decode("latin-1")
            line, *fields = head.split("\r\n")
            length = 0
            for field in fields:
                name, _, value = field.partition(":")
                if name.lower() == "content-length":
                    length = int(value)
                elif name.lower() == "transfer-encoding":
                    raise ValueError("a request body without a length")
            if len(self.buffer) < end + 4 + length:
                return
            body = bytes(self.buffer[end + 4 : end + 4 + length])
            del self.buffer[: end + 4 + length]
            self.answer(line.split(" ")[1], body)

    def respond(self, body: bytes, status: str = "200 OK", extra: str = "") -> None:
        head = f"HTTP/1.1 {status}\r\ncontent-type: application/json\r\n{extra}"
        self.transport.write(f"{head}content-length: {len(body)}\r\n\r\n".encode() + body)

    def answer(self, path: str, body: bytes) -> None:
        provider = self.provider
        route, _, query = path.partition("?")
        if route == "/stats":
            stats = {"calls": provider.calls, "active": provider.active}
            self.respond(json.dumps(stats).encode())
        elif route == "/pace":
            provider.interval = float(query.removeprefix("ms=")) / 1000
            self.respond(b"{}")
        elif route in fake_provider.CHAT_PATHS or route == fake_provider.EMBEDDINGS_PATH:
            if provider.keep and provider.kept < KEPT:
                provider.kept += 1
                provider.keep.write(json.dumps({"path": path, "body": body.decode()}) + "\n")
                provider.keep.flush()
            self.model_call(route, body)
        else:
            provider.calls["unknown"] += 1
            self.respond(b"{}", "404 Not Found")

    def model_call(self, route: str, body: bytes) -> None:
        provider = self.provider
        request = json.loads(body)
        if route == fake_provider.EMBEDDINGS_PATH:
            provider.calls["embedding"] += 1
            self.respond(provider.embeddings(request))
            return
        generation_id = f"bench-gen-{provider.calls.total():016x}"
        if request.get("stream") is True:
            provider.calls["reply"] += 1
            self.stream(generation_id, stream_events(request, generation_id))
        else:
            kind = kind_of(request)
            provider.calls[kind] += 1
            reply, usage = fake_provider.turn_answer(
                judged(request) if kind == "evaluation" else request
            )
            message = {"role": "assistant", "content": reply}
            answer = {
                "id": generation_id,
                "model": request.get("model"),
                "choices": [{"message": message, "finish_reason": "stop"}],
                "usage": usage,
            }
            extra = f"x-generation-id: {generation_id}\r\n"
            self.respond(fake_provider.compact(answer), extra=extra)

    def stream(self, generation_id: str, events: list[bytes]) -> None:
        head = (
            "HTTP/1.1 200 OK\r\ncontent-type: text/event-stream\r\n"
            f"x-generation-id: {generation_id}\r\ntransfer-encoding: chunked\r\n\r\n"
        ).encode()
        interval = self.provider.interval
        if not interval:
            self.transport.write(head + b"".join(map(chunked, events)) + b"0\r\n\r\n")
            return
        self.streaming = True
        self.provider.active += 1
        self.transport.write(head + chunked(events[0]))
        loop = asyncio.get_running_loop()
        # Against the clock, so that a late chunk does not make the next one late.
        self.step(loop, loop.time(), interval, events, 1)

    def step(self, loop, began: float, interval: float, events: list[bytes], sent: int) -> None:
        def send() -> None:
            if not self.streaming:
                return
            if sent < len(events) - 1:
                self.transport.write(chunked(events[sent]))
                self.step(loop, began, interval, events, sent + 1)
                return
            self.transport.write(chunked(events[sent]) + b"0\r\n\r\n")
            self.streaming = False
            self.provider.active -= 1
            self.serve()

        loop.call_at(began + sent * interval, send)


async def serve(keep) -> None:
    provider = Provider(keep)
    loop = asyncio.get_running_loop()
    server = await loop.create_server(lambda: Connection(provider), "127.0.0.1", 0, backlog=1024)
    print(server.sockets[0].getsockname()[1], flush=True)
    await server.serve_forever()


def main() -> None:
    fake_provider.exit_with_parent()
    parser = argparse.ArgumentParser(description="The benchmark's model provider.")
    parser.add_argument("--keep", type=argparse.FileType("w", encoding="utf-8"))
    asyncio.run(serve(parser.parse_args().keep))


if __name__ == "__main__":
    main()
