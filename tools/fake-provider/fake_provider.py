#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A deterministic fake model provider for the eros_llm tests and the differential rig.

    python3 fake_provider.py --port <n> [--script <file>] --log <file> [--turn]
                             [--tls-cert <pem> --tls-key <pem>]

Standard library only. It listens on 127.0.0.1 (HTTP/1.1, keep-alive; TLS when a certificate is
given). With `--port 0` the kernel picks the port; the first stdout line is the bound port
number (printed for any `--port`, flushed). The log file is truncated at start and gets one JSON
line per request, written before the response starts:

    {"method", "path", "headers": {lowercase name: value}, "body": <parsed JSON or {"$text": raw}>,
     "conn": "<peer port>"}

`path` is the request target as sent: the path with its query, the full URL for an absolute-form
request line (`POST http://host/path`, how an HTTP proxy client talks), `host:port` for CONNECT.
`headers` leaves out host, content-length, connection, transfer-encoding and `accept: */*`;
repeated headers are joined with ", ". An empty body is `{"$text": ""}`; bytes that are not UTF-8
are decoded with U+FFFD for the text.

A HEAD request is answered with the head alone.

With `--turn` the default chat answers are those a chat turn of the engine needs, and each log
line also has `"raw"`, the body as text (bytes that are not UTF-8 as lone surrogates, Python's
`surrogateescape`). A streamed call gets a reply of a few sentences. A call that is not streamed
gets what its system prompt asks for: an affinity verdict, a feeling clause, or the echo when it
asks for neither. Text and usage come from a hash of the messages other than the system prompt,
so two servers whose prompts differ only in the clock and the nudge dice get the same answer; the
generation id comes from the whole body, as without `--turn`.

Endpoints. `POST /api/v1/chat/completions` and `POST /v1/chat/completions` (streamed when the
body has `"stream": true`) and `POST /v1/embeddings` answer deterministically when no rule
matches. Any other request no rule matches gets a 404, a chat body that is not a JSON object a
400, both OpenRouter-shaped errors. An absolute-form request is served as its path. CONNECT
tunnels to the target, unless a rule whose `match.path` is the target (`host:port`) answers it:
then the rule's `respond` is the answer and the connection closes after it (a 200 opens no
tunnel, so a client that goes on to a TLS handshake sees the connection end).

Script (`--script`): `{"rules": [{"match": {"path"?, "model"?, "body_contains"?}, "times"?: n,
"respond": {...}}]}`. A rule matches when every key in `match` holds: `path` equals the served
path (or the path with its query), `model` equals the body's `model`, `body_contains` is a
substring of the body text. The first rule in order that matches and has uses left (`times`,
default 1) wins and loses one use. `respond`:

    status        200 unless given.
    delay_ms      the wait before the response's head, none unless given.
    headers       sent as given; a script `content-length` replaces the computed one. In a value,
                  `{{query:<name>}}` is the request's query parameter `<name>`, form-decoded
                  (empty when it has none), so a `location` can name an origin the case knows.
    body          any JSON value, sent compact; `content-type: application/json` unless given.
    body_text     a string sent as UTF-8.
    body_b64      base64 of the body bytes.
    chunks        [{"data": str | "b64": str, "repeat"?: n, "delay_ms"?: n}]: chunked
                  transfer-encoding, `content-type: text/event-stream` unless given; each
                  non-empty chunk is one write of its bytes `repeat` times over (default 1), sent
                  `delay_ms` after the previous one. An empty chunk writes nothing.
    end           after the response: "close" drops the connection (a chunked body gets no
                  terminating chunk), "stall" holds it open writing nothing until the client
                  closes, "reset" closes it with SO_LINGER 0 so the client sees a reset.
                  Without `end` a chunked body is terminated and the connection stays usable.
    delay_ms      the head goes out this long after the request came.
    openrouter_error  {"status", "code", "message", "metadata"?}: that status and the body
                  {"error": {"code", "message", "metadata"?}}; it replaces `status` and `body*`.

A respond with none of `body*`, `chunks` and `openrouter_error` has an empty body. In `body_text`
and a chunk's `data`, `{{url}}` is the URL the request was sent to as its client wrote it
(`http://` or `https://`, the `host` header, the request target), so that an error text can echo
it.
"""

import argparse
import base64
import hashlib
import http.server
import json
import math
import os
import re
import select
import socket
import socketserver
import ssl
import struct
import sys
import threading
import time
import urllib.parse
from http import HTTPStatus

CHAT_PATHS = ("/api/v1/chat/completions", "/v1/chat/completions")
EMBEDDINGS_PATH = "/v1/embeddings"
UNLOGGED_HEADERS = frozenset(("host", "content-length", "connection", "transfer-encoding"))
ABSOLUTE_FORM = re.compile(r"^[A-Za-z][A-Za-z0-9+.-]*://")
QUERY_PLACEHOLDER = re.compile(r"\{\{query:([^}]*)\}\}")
URL_PLACEHOLDER = "{{url}}"
STREAM_FRAME_CODE_POINTS = 8
DEFAULT_DIMENSION = 512


def compact(value) -> bytes:
    return json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode("utf-8", "replace")


def reject_constant(name: str):
    raise ValueError(f"non-finite JSON number {name}")


def content_text(content) -> str:
    """A message's text: a string as it is, a list of parts as its text parts joined."""
    if isinstance(content, str):
        return content
    if isinstance(content, list):
        return "".join(
            part["text"]
            for part in content
            if isinstance(part, dict) and isinstance(part.get("text"), str)
        )
    return ""


def chat_facts(request: dict, raw: bytes) -> tuple[str, str, dict]:
    """The generation id, the reply text and the usage block of a default chat answer."""
    generation_id = "fake-gen-" + hashlib.sha256(raw).hexdigest()[:16]
    messages = request.get("messages")
    texts = (
        [content_text(m.get("content")) for m in messages if isinstance(m, dict)]
        if isinstance(messages, list)
        else []
    )
    reply = "echo: " + (texts[-1] if texts else "")
    prompt = sum(len(text) for text in texts)
    usage = {
        "prompt_tokens": prompt,
        "completion_tokens": len(reply),
        "total_tokens": prompt + len(reply),
    }
    return generation_id, reply, usage


REPLY_SENTENCES = (
    "下午的雨停了，窗台上还留着一圈水印。",
    "Tu Fu has a line about evenings like this, and it escapes me.",
    "我刚把一本旧书放回架上，指尖还有灰。",
    "It's quiet here, the \"good\" kind of quiet. 🌧️",
    "你说的那句，我想了一会儿……还没想完。",
    "The lamp by the reading room flickers at 5:30, every day.",
    "茶凉了一半，正好能喝。",
    "I kept the margin notes; someone's café receipt is still in there.",
)


def _verdict(warmth, trust, intrigue, intimacy, tension, patience, reason) -> dict:
    """An affinity verdict in the shape the engine reads; a negative grade is a `down`."""
    graded = {
        axis: {"grade": abs(grade), "direction": "down" if grade < 0 else "up"}
        for axis, grade in (
            ("trust", trust),
            ("intrigue", intrigue),
            ("intimacy", intimacy),
            ("tension", tension),
        )
    }
    return {"warmth": warmth, **graded, "patience": patience, "reason": reason}


VERDICTS = (
    _verdict(2, 0, 0, 0, 0, 2, "平平常常的一句，听过就过去了。"),
    _verdict(3, 1, 2, 0, 1, 3, "他问得很轻，我反而想多说一点。"),
    _verdict(3, 2, 1, 1, 0, 2, "他难得说了句心里话，有点戳到我。"),
    _verdict(1, -1, -1, 0, 1, 1, "这句话有点敷衍，我不太想接。"),
)
FEELING_CLAUSES = (
    "他在的时候，屋子好像没那么空，我还没打算告诉他。",
    "说不上热络，但我会留意他什么时候来。",
    "最近话里有点刺，我想先看看再说。",
)


def turn_answer(request: dict) -> tuple[str, dict]:
    """The reply text and the usage block of a `--turn` chat answer."""
    messages = request.get("messages")
    said = [
        (m.get("role"), content_text(m.get("content")))
        for m in (messages if isinstance(messages, list) else [])
        if isinstance(m, dict)
    ]
    system = "\n".join(text for role, text in said if role == "system")
    said = [(role, text) for role, text in said if role != "system"]
    digest = hashlib.sha256(compact(said)).digest()
    if request.get("stream") is True:
        count = len(REPLY_SENTENCES)
        first = digest[0] % count
        picks = [(first + step * (1 + digest[1] % 3)) % count for step in range(2 + digest[2] % 2)]
        reply = "\n".join(REPLY_SENTENCES[pick] for pick in picks)
    elif '"patience"' in system and '"grade"' in system:
        verdict = json.dumps(VERDICTS[digest[0] % len(VERDICTS)], ensure_ascii=False)
        # Models fence their JSON now and then, and the engine reads it all the same.
        reply = f"```json\n{verdict}\n```" if digest[1] % 4 == 0 else verdict
    elif '"clause"' in system:
        clause = FEELING_CLAUSES[digest[0] % len(FEELING_CLAUSES)]
        reply = json.dumps({"clause": clause}, ensure_ascii=False)
    else:
        reply = "echo: " + (said[-1][1] if said else "")
    prompt = sum(len(text) for _, text in said)
    usage = {
        "prompt_tokens": prompt,
        "completion_tokens": len(reply),
        "total_tokens": prompt + len(reply),
        "cost": (3 * prompt + 7 * len(reply)) / 1e7,
        "prompt_tokens_details": {"cached_tokens": 0},
    }
    return reply, usage


def embedding(text: str, dimension: int) -> list[float]:
    """Element j is a SHA-256 word of text || u32_be(j // 8) scaled to [-1, 1); unit length."""
    data = text.encode("utf-8")
    values: list[float] = []
    for block_index in range((dimension + 7) // 8):
        block = hashlib.sha256(data + struct.pack(">I", block_index)).digest()
        for word in range(8):
            values.append(int.from_bytes(block[4 * word : 4 * word + 4], "big") / 2**32 * 2 - 1)
    del values[dimension:]
    norm = math.sqrt(math.fsum(v * v for v in values))
    return [v / norm for v in values] if norm else values


def embedding_dimension(request: dict) -> int:
    key = "output_dimension" if "input_type" in request else "dimensions"
    dimension = request.get(key)
    return dimension if isinstance(dimension, int) and dimension >= 0 else DEFAULT_DIMENSION


def sse(payload) -> bytes:
    return b"data: " + compact(payload) + b"\n\n"


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    disable_nagle_algorithm = True  # every scripted chunk leaves as its own segment

    def setup(self) -> None:
        if self.server.tls_context is not None:
            self.request = self.server.tls_context.wrap_socket(self.request, server_side=True)
        super().setup()

    def finish(self) -> None:
        super().finish()
        if self.server.tls_context is not None:
            self.connection.close()  # the wrapped socket; the server only knows the raw one

    def log_message(self, format, *args) -> None:
        pass  # the log file is the record; stderr stays quiet

    # Any method is recorded and routed; only POST reaches the default endpoints.
    def do_POST(self) -> None:
        raw = self.read_body()
        text = raw.decode("utf-8", "replace")
        try:
            parsed = json.loads(text, parse_constant=reject_constant)
            logged = parsed
        except ValueError:
            parsed = None
            logged = {"$text": text}
        request = parsed if isinstance(parsed, dict) else None

        target = self.path
        served = target
        if ABSOLUTE_FORM.match(target):
            url = urllib.parse.urlsplit(target)
            served = (url.path or "/") + ("?" + url.query if url.query else "")
        route = served.split("?", 1)[0]
        entry = self.entry(self.command, target, logged)
        if self.server.turn:
            entry["raw"] = raw.decode("utf-8", "surrogateescape")
        self.server.record(entry)

        model = request.get("model") if request is not None else None
        spec = self.server.pick_rule({route, served}, model, text)
        if spec is not None:
            self.send_scripted(spec, urllib.parse.parse_qs(urllib.parse.urlsplit(served).query))
        elif self.command == "POST" and route in CHAT_PATHS:
            if request is None:
                self.send_error_body(400, "chat request body is not a JSON object")
            else:
                self.send_default_chat(request, raw)
        elif self.command == "POST" and route == EMBEDDINGS_PATH:
            if request is None:
                self.send_error_body(400, "embeddings request body is not a JSON object")
            else:
                self.send_default_embeddings(request)
        else:
            self.send_error_body(404, f"fake provider has no route for {self.command} {route}")

    do_GET = do_HEAD = do_PUT = do_PATCH = do_DELETE = do_POST

    def do_CONNECT(self) -> None:
        self.server.record(self.entry("CONNECT", self.path, {"$text": ""}))
        spec = self.server.pick_rule({self.path}, None, "", path_required=True)
        if spec is not None:
            self.close_connection = True
            self.send_scripted(spec, {})
            return
        host, _, port = self.path.rpartition(":")
        try:
            upstream = socket.create_connection((host.strip("[]"), int(port)), timeout=5)
        except (OSError, ValueError):
            self.send_error_body(502, f"fake provider cannot reach {self.path}")
            return
        self.close_connection = True
        with upstream:
            upstream.settimeout(None)
            self.wfile.write(b"HTTP/1.1 200 Connection Established\r\n\r\n")
            self.relay(upstream)

    def relay(self, upstream: socket.socket) -> None:
        """Copy bytes both ways until both sides have finished sending."""
        peers = {self.connection: upstream, upstream: self.connection}
        try:
            while peers:
                readable, _, _ = select.select(list(peers), [], [])
                for source in readable:
                    data = source.recv(65536)
                    if data:
                        peers[source].sendall(data)
                    else:
                        peers[source].shutdown(socket.SHUT_WR)
                        del peers[source]
        except OSError:
            pass

    def read_body(self) -> bytes:
        if "chunked" in self.headers.get("Transfer-Encoding", "").lower():
            body = bytearray()
            while True:
                size = int(self.rfile.readline().split(b";")[0].strip() or b"0", 16)
                if size == 0:
                    while self.rfile.readline().strip():
                        pass  # trailers
                    return bytes(body)
                body += self.rfile.read(size)
                self.rfile.readline()
        length = int(self.headers.get("Content-Length") or 0)
        return self.rfile.read(length) if length else b""

    def entry(self, method: str, path: str, body) -> dict:
        headers: dict[str, str] = {}
        for name, value in self.headers.items():
            name, value = name.lower(), value.strip()
            if name in UNLOGGED_HEADERS or (name == "accept" and value == "*/*"):
                continue
            headers[name] = f"{headers[name]}, {value}" if name in headers else value
        return {
            "method": method,
            "path": path,
            "headers": headers,
            "body": body,
            "conn": str(self.client_address[1]),
        }

    def write_head(self, status: int, headers: dict[str, str]) -> None:
        try:
            phrase = HTTPStatus(status).phrase
        except ValueError:
            phrase = "Status"
        lines = [f"HTTP/1.1 {status} {phrase}"] + [
            f"{name}: {value}" for name, value in headers.items()
        ]
        self.wfile.write(("\r\n".join(lines) + "\r\n\r\n").encode("utf-8"))
        if headers.get("connection", "").lower() == "close":
            self.close_connection = True

    def send_body(self, status: int, headers: dict[str, str], body: bytes) -> None:
        headers = {name.lower(): value for name, value in headers.items()}
        headers.setdefault("content-length", str(len(body)))
        self.write_head(status, headers)
        if self.command != "HEAD":
            self.wfile.write(body)

    def send_error_body(self, status: int, message: str) -> None:
        body = compact({"error": {"code": status, "message": message}})
        self.send_body(status, {"content-type": "application/json"}, body)

    def send_chunked(self, status: int, headers: dict[str, str], chunks, end: str | None) -> None:
        """`chunks` yields (delay seconds, data bytes)."""
        headers = {
            name.lower(): value
            for name, value in headers.items()
            if name.lower() not in ("content-length", "transfer-encoding")
        }
        headers["transfer-encoding"] = "chunked"
        self.write_head(status, headers)
        if self.command == "HEAD":
            if end is not None:
                self.finish_with(end)
            return
        for delay, data in chunks:
            if delay:
                time.sleep(delay)
            if data:  # a zero-size chunk would end the body
                self.wfile.write(b"%x\r\n" % len(data) + data + b"\r\n")
        if end is None:
            self.wfile.write(b"0\r\n\r\n")
        else:
            self.finish_with(end)

    def finish_with(self, end: str) -> None:
        if end == "close":
            self.close_connection = True
        elif end == "stall":
            self.close_connection = True
            try:
                while self.connection.recv(4096):
                    pass
            except OSError:
                pass
        elif end == "reset":
            self.close_connection = True
            self.connection.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
            self.rfile.close()  # the socket closes for real only once the makefile is gone
            self.connection.close()
        else:
            raise ValueError(f"unknown end {end!r}")

    def send_scripted(self, spec: dict, query: dict[str, list[str]]) -> None:
        time.sleep(spec.get("delay_ms", 0) / 1000)
        status = spec.get("status", 200)
        headers = {
            name: QUERY_PLACEHOLDER.sub(lambda m: query.get(m.group(1), [""])[0], value)
            for name, value in spec.get("headers", {}).items()
        }
        names = {name.lower() for name in headers}
        end = spec.get("end")
        scheme = "https" if self.server.tls_context is not None else "http"
        url = self.path
        if not ABSOLUTE_FORM.match(url):
            url = f"{scheme}://{self.headers.get('Host', '')}{url}"

        def text(value: str) -> bytes:
            return value.replace(URL_PLACEHOLDER, url).encode("utf-8", "replace")


        def default(name: str, value: str) -> None:
            if name not in names:
                headers[name] = value

        if "openrouter_error" in spec:
            error = spec["openrouter_error"]
            status = error["status"]
            payload = {"code": error["code"], "message": error["message"]}
            if "metadata" in error:
                payload["metadata"] = error["metadata"]
            default("content-type", "application/json")
            body = compact({"error": payload})
        elif "chunks" in spec:
            default("content-type", "text/event-stream")
            chunks = (
                (
                    chunk.get("delay_ms", 0) / 1000,
                    (
                        text(chunk["data"])
                        if "data" in chunk
                        else base64.b64decode(chunk["b64"])
                    )
                    * chunk.get("repeat", 1),
                )
                for chunk in spec["chunks"]
            )
            self.send_chunked(status, headers, chunks, end)
            return
        elif "body" in spec:
            default("content-type", "application/json")
            body = compact(spec["body"])
        elif "body_text" in spec:
            body = text(spec["body_text"])
        elif "body_b64" in spec:
            body = base64.b64decode(spec["body_b64"])
        else:
            body = b""
        self.send_body(status, headers, body)
        if end is not None:
            self.finish_with(end)

    def send_default_chat(self, request: dict, raw: bytes) -> None:
        generation_id, reply, usage = chat_facts(request, raw)
        if self.server.turn:
            reply, usage = turn_answer(request)
        model = request.get("model")
        headers = {"x-generation-id": generation_id}
        if request.get("stream") is True:
            headers["content-type"] = "text/event-stream"
            frames = [
                (
                    0,
                    sse(
                        {
                            "id": generation_id,
                            "model": model,
                            "choices": [
                                {"delta": {"content": reply[i : i + STREAM_FRAME_CODE_POINTS]}}
                            ],
                        }
                    ),
                )
                for i in range(0, len(reply), STREAM_FRAME_CODE_POINTS)
            ]
            final = {
                "id": generation_id,
                "model": model,
                "choices": [{"delta": {}, "finish_reason": "stop"}],
                "usage": usage,
            }
            frames += [(0, sse(final)), (0, b"data: [DONE]\n\n")]
            self.send_chunked(200, headers, frames, None)
            return
        headers["content-type"] = "application/json"
        body = {
            "id": generation_id,
            "model": model,
            "choices": [
                {"message": {"role": "assistant", "content": reply}, "finish_reason": "stop"}
            ],
            "usage": usage,
        }
        self.send_body(200, headers, compact(body))

    def send_default_embeddings(self, request: dict) -> None:
        inputs = request.get("input", [])
        if not isinstance(inputs, list):
            inputs = [inputs]
        texts = [item if isinstance(item, str) else json.dumps(item) for item in inputs]
        dimension = embedding_dimension(request)
        body = {
            "object": "list",
            "data": [
                {"object": "embedding", "embedding": embedding(text, dimension), "index": index}
                for index, text in enumerate(texts)
            ],
            "model": request.get("model"),
            "usage": {"total_tokens": sum(len(text) for text in texts)},
        }
        self.send_body(200, {"content-type": "application/json"}, compact(body))


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 128

    def server_bind(self):
        # HTTPServer's own looks up the address's name, which hangs where DNS does not answer.
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]

    def __init__(
        self,
        port: int,
        rules: list,
        log_file,
        tls_context: ssl.SSLContext | None,
        turn: bool = False,
    ) -> None:
        self.turn = turn
        self.rules = rules
        self.remaining = [rule.get("times", 1) for rule in rules]
        self.log_file = log_file
        self.tls_context = tls_context
        self.lock = threading.Lock()
        super().__init__(("127.0.0.1", port), Handler)

    def record(self, entry: dict) -> None:
        line = json.dumps(entry, separators=(",", ":")) + "\n"
        with self.lock:
            self.log_file.write(line)
            self.log_file.flush()

    def pick_rule(
        self, paths: set[str], model, text: str, path_required: bool = False
    ) -> dict | None:
        """The `respond` of the first rule that matches and has uses left, which loses one.
        With `path_required` only a rule that names one of `paths` matches."""
        with self.lock:
            for index, rule in enumerate(self.rules):
                match = rule.get("match", {})
                if (
                    self.remaining[index] > 0
                    and ("path" in match or not path_required)
                    and ("path" not in match or match["path"] in paths)
                    and ("model" not in match or match["model"] == model)
                    and ("body_contains" not in match or match["body_contains"] in text)
                ):
                    self.remaining[index] -= 1
                    return rule.get("respond", {})
        return None

    def handle_error(self, request, client_address) -> None:
        # A client that hangs up, resets or fails the TLS handshake is not an error here.
        if not isinstance(sys.exc_info()[1], OSError):
            super().handle_error(request, client_address)


def exit_with_parent() -> None:
    """Exits once the process that started this one has gone. A test process that crashes leaves
    its fake behind, and an orphan holding the test's stderr keeps the runner waiting on it."""
    parent = os.getppid()

    def watch() -> None:
        while os.getppid() == parent:
            time.sleep(0.2)
        os._exit(0)

    threading.Thread(target=watch, daemon=True).start()


def main() -> None:
    exit_with_parent()
    parser = argparse.ArgumentParser(description="Deterministic fake model provider.")
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--script")
    parser.add_argument("--log", required=True)
    parser.add_argument("--turn", action="store_true", help="answer the calls of a chat turn")
    parser.add_argument("--tls-cert")
    parser.add_argument("--tls-key")
    args = parser.parse_args()
    if bool(args.tls_cert) != bool(args.tls_key):
        parser.error("--tls-cert and --tls-key go together")

    rules = []
    if args.script:
        with open(args.script, encoding="utf-8") as script:
            rules = json.load(script)["rules"]
    tls_context = None
    if args.tls_cert:
        tls_context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls_context.minimum_version = ssl.TLSVersion.TLSv1_2
        tls_context.load_cert_chain(args.tls_cert, args.tls_key)
        tls_context.set_alpn_protocols(["http/1.1"])

    with open(args.log, "w", encoding="utf-8") as log_file:
        server = Server(args.port, rules, log_file, tls_context, args.turn)
        print(server.server_address[1], flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
