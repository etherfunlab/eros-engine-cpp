# SPDX-License-Identifier: MIT
"""Tests tools/fake-provider/fake_provider.py; each test starts the server as a subprocess.

Run: python3 -m unittest tools/tests/fake_provider_test.py
"""

import base64
import hashlib
import http.client
import json
import math
import os
import select
import signal
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import textwrap
import time
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / "tools" / "fake-provider" / "fake_provider.py"
TESTDATA = REPO / "tools" / "fake-provider" / "testdata"
SOCKET_TIMEOUT = 10


class Provider:
    """One running fake provider. Reads its port from the first stdout line."""

    def __init__(self, test: unittest.TestCase, rules=None, *extra: str):
        tmp = tempfile.TemporaryDirectory()
        test.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        self.log_path = root / "log.jsonl"
        stderr_path = root / "stderr.txt"
        command = [sys.executable, str(SCRIPT), "--port", "0", "--log", str(self.log_path)]
        if rules is not None:
            script_path = root / "script.json"
            script_path.write_text(json.dumps({"rules": rules}), encoding="utf-8")
            command += ["--script", str(script_path)]
        with stderr_path.open("w") as stderr:
            self.process = subprocess.Popen(
                command + list(extra), stdout=subprocess.PIPE, stderr=stderr, text=True
            )
        test.addCleanup(self.stop)
        first_line = self.process.stdout.readline()
        if not first_line:
            raise RuntimeError("fake provider did not start: " + stderr_path.read_text())
        self.port = int(first_line)

    def stop(self) -> None:
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.process.stdout.close()

    def connect(self) -> http.client.HTTPConnection:
        return http.client.HTTPConnection("127.0.0.1", self.port, timeout=SOCKET_TIMEOUT)

    def raw(self) -> socket.socket:
        return socket.create_connection(("127.0.0.1", self.port), timeout=SOCKET_TIMEOUT)

    def post(self, path: str, payload, headers=None):
        """One POST on a fresh connection. Returns (status, headers dict, body bytes)."""
        conn = self.connect()
        try:
            body = payload if isinstance(payload, bytes) else json.dumps(payload).encode()
            conn.request("POST", path, body=body, headers=headers or {})
            resp = conn.getresponse()
            return resp.status, {k.lower(): v for k, v in resp.getheaders()}, resp.read()
        finally:
            conn.close()

    def log(self) -> list[dict]:
        text = self.log_path.read_text(encoding="utf-8")
        return [json.loads(line) for line in text.splitlines()]


def tls_context(cafile: str | None = None) -> ssl.SSLContext:
    """A verifying client context that takes TLS 1.2 or later; `cafile` is the CA it trusts."""
    context = ssl.create_default_context(cafile=cafile)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    return context


def post_bytes(path: str, payload, extra_headers: str = "") -> bytes:
    body = json.dumps(payload).encode()
    head = f"POST {path} HTTP/1.1\r\nHost: x\r\nContent-Length: {len(body)}\r\n{extra_headers}\r\n"
    return head.encode() + body


def read_head(stream) -> tuple[str, dict]:
    status = stream.readline().decode().rstrip("\r\n")
    headers = {}
    while (line := stream.readline().decode().rstrip("\r\n")) != "":
        name, _, value = line.partition(":")
        headers[name.lower()] = value.strip()
    return status, headers


def read_chunk(stream) -> bytes | None:
    """One HTTP chunk's data, or None for the terminating zero-size chunk."""
    size = int(stream.readline().split(b";")[0], 16)
    if size == 0:
        assert stream.readline() == b"\r\n"
        return None
    data = stream.read(size)
    assert stream.readline() == b"\r\n"
    return data


def chat_request(model="m", content="hello", stream=False) -> dict:
    request = {"model": model, "messages": [{"role": "user", "content": content}]}
    if stream:
        request["stream"] = True
    return request


def expected_embedding(text: str, dimension: int) -> list[float]:
    raw = []
    for block_index in range((dimension + 7) // 8):
        block = hashlib.sha256(text.encode("utf-8") + struct.pack(">I", block_index)).digest()
        for k in range(8):
            raw.append(struct.unpack(">I", block[4 * k : 4 * k + 4])[0] / 2**32 * 2 - 1)
    raw = raw[:dimension]
    norm = math.sqrt(math.fsum(x * x for x in raw))
    return [x / norm for x in raw]


class DefaultsTest(unittest.TestCase):
    def test_default_chat_echo(self) -> None:
        provider = Provider(self)
        # Code points, not bytes or UTF-16 units: the emoji counts 1, the CJK characters 1 each.
        first = "héllo \U0001f600 你好"
        request = {
            "model": "vendor/some-model",
            "messages": [
                {"role": "system", "content": "be brief"},
                {"role": "user", "content": first},
                {"role": "user", "content": "last words"},
            ],
        }
        raw = json.dumps(request).encode()
        for path in ("/api/v1/chat/completions", "/v1/chat/completions"):
            status, headers, body = provider.post(path, raw)
            self.assertEqual(status, 200)
            gen_id = "fake-gen-" + hashlib.sha256(raw).hexdigest()[:16]
            self.assertEqual(headers["x-generation-id"], gen_id)
            self.assertEqual(headers["content-type"], "application/json")
            reply = "echo: last words"
            prompt = len("be brief") + len(first) + len("last words")
            self.assertEqual(len(first), 10)
            self.assertEqual(
                json.loads(body),
                {
                    "id": gen_id,
                    "model": "vendor/some-model",
                    "choices": [
                        {
                            "message": {"role": "assistant", "content": reply},
                            "finish_reason": "stop",
                        }
                    ],
                    "usage": {
                        "prompt_tokens": prompt,
                        "completion_tokens": len(reply),
                        "total_tokens": prompt + len(reply),
                    },
                },
            )

    def test_default_stream_frames_end_with_done(self) -> None:
        provider = Provider(self)
        reply_text = "你好\U0001f600 " + "x" * 20
        request = chat_request(model="s", content=reply_text, stream=True)
        raw = json.dumps(request).encode()
        status, headers, body = provider.post("/v1/chat/completions", raw)
        self.assertEqual(status, 200)
        self.assertEqual(headers["content-type"], "text/event-stream")
        self.assertEqual(headers["transfer-encoding"], "chunked")
        gen_id = "fake-gen-" + hashlib.sha256(raw).hexdigest()[:16]
        self.assertEqual(headers["x-generation-id"], gen_id)

        text = body.decode("utf-8")
        self.assertTrue(text.endswith("\n\n"))
        frames = text[: -len("\n\n")].split("\n\n")
        self.assertEqual(frames[-1], "data: [DONE]")
        payloads = []
        for frame in frames[:-1]:
            self.assertTrue(frame.startswith("data: "))
            payloads.append(json.loads(frame[len("data: ") :]))

        reply = "echo: " + reply_text
        content_frames, final = payloads[:-1], payloads[-1]
        pieces = [f["choices"][0]["delta"]["content"] for f in content_frames]
        self.assertTrue(all(0 < len(p) <= 8 for p in pieces))
        self.assertTrue(all(len(p) == 8 for p in pieces[:-1]))
        self.assertEqual("".join(pieces), reply)
        for frame in content_frames:
            self.assertEqual(list(frame), ["id", "model", "choices"])
            self.assertEqual(frame["id"], gen_id)
            self.assertEqual(frame["model"], "s")
            self.assertEqual(list(frame["choices"][0]), ["delta"])
        prompt = len(reply_text)
        self.assertEqual(
            final,
            {
                "id": gen_id,
                "model": "s",
                "choices": [{"delta": {}, "finish_reason": "stop"}],
                "usage": {
                    "prompt_tokens": prompt,
                    "completion_tokens": len(reply),
                    "total_tokens": prompt + len(reply),
                },
            },
        )

    def test_default_embeddings_voyage_shape_deterministic_unit_vectors(self) -> None:
        request = {
            "input": ["alpha", "你好 \U0001f600"],
            "model": "voyage-4",
            "input_type": "document",
        }
        bodies = []
        for _ in range(2):
            provider = Provider(self)
            status, headers, body = provider.post("/v1/embeddings", request)
            self.assertEqual(status, 200)
            self.assertEqual(headers["content-type"], "application/json")
            bodies.append(body)
        self.assertEqual(bodies[0], bodies[1])

        parsed = json.loads(bodies[0])
        self.assertEqual(parsed["object"], "list")
        self.assertEqual(parsed["model"], "voyage-4")
        self.assertEqual(parsed["usage"], {"total_tokens": len("alpha") + len("你好 \U0001f600")})
        self.assertEqual([d["index"] for d in parsed["data"]], [0, 1])
        for datum, text in zip(parsed["data"], request["input"]):
            self.assertEqual(datum["object"], "embedding")
            vector = datum["embedding"]
            self.assertEqual(len(vector), 512)
            self.assertLess(abs(math.sqrt(math.fsum(x * x for x in vector)) - 1), 1e-12)
            for got, want in zip(vector, expected_embedding(text, 512)):
                self.assertAlmostEqual(got, want, delta=1e-12)
        self.assertNotEqual(parsed["data"][0]["embedding"], parsed["data"][1]["embedding"])

        provider = Provider(self)
        _, _, body = provider.post(
            "/v1/embeddings", dict(request, output_dimension=20, input="single")
        )
        parsed = json.loads(body)
        self.assertEqual(len(parsed["data"]), 1)
        vector = parsed["data"][0]["embedding"]
        self.assertEqual(len(vector), 20)
        for got, want in zip(vector, expected_embedding("single", 20)):
            self.assertAlmostEqual(got, want, delta=1e-12)

    def test_openai_shape_uses_dimensions(self) -> None:
        provider = Provider(self)
        _, _, body = provider.post(
            "/v1/embeddings", {"input": ["a", "b"], "model": "m", "dimensions": 64}
        )
        parsed = json.loads(body)
        self.assertEqual([len(d["embedding"]) for d in parsed["data"]], [64, 64])
        for got, want in zip(parsed["data"][1]["embedding"], expected_embedding("b", 64)):
            self.assertAlmostEqual(got, want, delta=1e-12)
        # `dimensions` is read only from the OpenAI shape, `output_dimension` only from Voyage's.
        for ignored in (
            {"input": ["a"], "model": "m", "input_type": "query", "dimensions": 64},
            {"input": ["a"], "model": "m", "output_dimension": 64},
            {"input": ["a"], "model": "m"},
        ):
            _, _, body = provider.post("/v1/embeddings", ignored)
            self.assertEqual(len(json.loads(body)["data"][0]["embedding"]), 512)


class ScriptTest(unittest.TestCase):
    def test_rule_matches_by_model_and_body_and_times_out_to_default(self) -> None:
        rules = [
            {"match": {"model": "m1"}, "times": 2, "respond": {"body": {"who": "m1"}}},
            {
                "match": {"body_contains": "needle"},
                "respond": {"status": 418, "body_text": "teapot"},
            },
            {
                "match": {"path": "/v1/embeddings", "model": "m1"},
                "respond": {"body": {"who": "embed"}},
            },
            {
                "match": {"model": "m1", "body_contains": "both"},
                "respond": {"body": {"who": "both"}},
            },
        ]
        provider = Provider(self, rules)

        def chat(model, content):
            _, _, body = provider.post("/v1/chat/completions", chat_request(model, content))
            return json.loads(body)

        self.assertEqual(chat("m1", "a"), {"who": "m1"})
        # The first rule still has a use left and comes before the second: order decides.
        self.assertEqual(chat("m1", "needle"), {"who": "m1"})
        # Now the first rule is spent, so the body rule is next.
        status, _, body = provider.post("/v1/chat/completions", chat_request("m1", "needle"))
        self.assertEqual((status, body), (418, b"teapot"))
        # The body rule had times 1: back to the default echo.
        self.assertEqual(chat("m1", "needle")["choices"][0]["message"]["content"], "echo: needle")
        # Path and model together; the path rule is still unspent.
        _, _, body = provider.post("/v1/embeddings", {"model": "m1", "input": ["x"]})
        self.assertEqual(json.loads(body), {"who": "embed"})
        _, _, body = provider.post("/v1/embeddings", {"model": "m1", "input": ["x"]})
        self.assertEqual(json.loads(body)["object"], "list")
        # A rule that needs both model and body text does not match on one of them.
        self.assertEqual(chat("m1", "other")["choices"][0]["message"]["content"], "echo: other")
        self.assertEqual(chat("m2", "both")["choices"][0]["message"]["content"], "echo: both")

    def test_respond_body_forms_and_openrouter_error(self) -> None:
        rules = [
            {
                "match": {"body_contains": "json"},
                "respond": {"status": 201, "headers": {"X-Extra": "1"}, "body": [1, "你"]},
            },
            {
                "match": {"body_contains": "text"},
                "respond": {
                    "body_text": "<html>no</html>",
                    "headers": {"Content-Type": "text/html"},
                },
            },
            {
                "match": {"body_contains": "b64"},
                "respond": {"body_b64": base64.b64encode(b"\xff\xfe").decode()},
            },
            {"match": {"body_contains": "empty"}, "respond": {"status": 204}},
            {
                "match": {"body_contains": "limit"},
                "respond": {
                    "headers": {"retry-after": "7"},
                    "openrouter_error": {
                        "status": 429,
                        "code": 429,
                        "message": "slow down",
                        "metadata": {"a": 1},
                    },
                },
            },
            {
                "match": {"body_contains": "bare"},
                "respond": {
                    "openrouter_error": {"status": 502, "code": "upstream", "message": "bad"}
                },
            },
        ]
        provider = Provider(self, rules)

        def send(word):
            return provider.post("/v1/chat/completions", chat_request(content=word))

        status, headers, body = send("json")
        self.assertEqual(
            (status, headers["x-extra"], headers["content-type"]), (201, "1", "application/json")
        )
        self.assertEqual(body, '[1,"你"]'.encode("utf-8"))
        status, headers, body = send("text")
        self.assertEqual(
            (status, headers["content-type"], body), (200, "text/html", b"<html>no</html>")
        )
        status, headers, body = send("b64")
        self.assertEqual((status, body), (200, b"\xff\xfe"))
        self.assertNotIn("content-type", headers)
        status, headers, body = send("empty")
        self.assertEqual((status, headers["content-length"], body), (204, "0", b""))
        status, headers, body = send("limit")
        self.assertEqual(
            (status, headers["retry-after"], headers["content-type"]),
            (429, "7", "application/json"),
        )
        self.assertEqual(
            json.loads(body), {"error": {"code": 429, "message": "slow down", "metadata": {"a": 1}}}
        )
        status, _, body = send("bare")
        self.assertEqual(status, 502)
        self.assertEqual(json.loads(body), {"error": {"code": "upstream", "message": "bad"}})

    def test_chunk_delays_and_stall(self) -> None:
        partial = "你".encode("utf-8")[:2]
        rules = [
            {
                "match": {"body_contains": "stall"},
                "respond": {
                    "chunks": [
                        {"data": "a"},
                        {"data": "b", "delay_ms": 300},
                        {"b64": base64.b64encode(partial).decode()},
                        {"data": "", "delay_ms": 10},
                    ],
                    "end": "stall",
                },
            },
            {
                "match": {"body_contains": "finish"},
                "respond": {"chunks": [{"data": "hé"}, {"data": "z"}]},
            },
            {
                "match": {"body_contains": "repeat"},
                "respond": {"chunks": [{"data": "ab", "repeat": 3}, {"b64": "/w==", "repeat": 2}]},
            },
        ]
        provider = Provider(self, rules)

        sock = provider.raw()
        sock.sendall(post_bytes("/v1/chat/completions", chat_request(content="stall")))
        stream = sock.makefile("rb")
        status, headers = read_head(stream)
        self.assertEqual(status, "HTTP/1.1 200 OK")
        self.assertEqual(headers["content-type"], "text/event-stream")
        self.assertEqual(headers["transfer-encoding"], "chunked")
        self.assertEqual(read_chunk(stream), b"a")
        before = time.monotonic()
        self.assertEqual(read_chunk(stream), b"b")
        self.assertGreaterEqual(time.monotonic() - before, 0.25)
        self.assertEqual(read_chunk(stream), partial)
        # The empty chunk writes nothing and the stall writes nothing: no terminator, no EOF.
        sock.settimeout(0.6)
        with self.assertRaises(TimeoutError):
            sock.recv(1)
        stream.close()
        sock.close()
        # A stalled connection does not hold up the next one.
        status, _, _ = provider.post("/v1/chat/completions", chat_request())
        self.assertEqual(status, 200)

        # Without `end` the body is terminated, and the connection stays usable.
        sock = provider.raw()
        stream = sock.makefile("rb")
        sock.sendall(post_bytes("/v1/chat/completions", chat_request(content="finish")))
        read_head(stream)
        self.assertEqual(read_chunk(stream), "hé".encode("utf-8"))
        self.assertEqual(read_chunk(stream), b"z")
        self.assertIsNone(read_chunk(stream))
        sock.sendall(post_bytes("/v1/chat/completions", chat_request(content="again")))
        status, _ = read_head(stream)
        self.assertEqual(status, "HTTP/1.1 200 OK")
        stream.close()

        # `repeat` writes a chunk's bytes that many times over, as one chunk.
        sock = provider.raw()
        stream = sock.makefile("rb")
        sock.sendall(post_bytes("/v1/chat/completions", chat_request(content="repeat")))
        read_head(stream)
        self.assertEqual(read_chunk(stream), b"ababab")
        self.assertEqual(read_chunk(stream), b"\xff\xff")
        self.assertIsNone(read_chunk(stream))
        stream.close()
        sock.close()

    def test_end_close_drops_without_terminator(self) -> None:
        rules = [
            {
                "match": {"body_contains": "short"},
                "respond": {
                    "body_text": "abc",
                    "headers": {"Content-Length": "10"},
                    "end": "close",
                },
            },
            {"respond": {"chunks": [{"data": "x"}], "end": "close"}},
        ]
        provider = Provider(self, rules)
        sock = provider.raw()
        stream = sock.makefile("rb")
        sock.sendall(post_bytes("/v1/chat/completions", chat_request(content="short")))
        _, headers = read_head(stream)
        # The script's own content-length is sent as given: the body ends before it is complete.
        self.assertEqual(headers["content-length"], "10")
        self.assertEqual(stream.read(), b"abc")
        stream.close()
        sock.close()

        sock = provider.raw()
        stream = sock.makefile("rb")
        sock.sendall(post_bytes("/v1/chat/completions", chat_request()))
        read_head(stream)
        self.assertEqual(read_chunk(stream), b"x")
        self.assertEqual(stream.read(), b"")
        stream.close()
        sock.close()

    def test_a_head_can_come_late(self) -> None:
        provider = Provider(self, [{"respond": {"body": {}, "delay_ms": 300}}])
        before = time.monotonic()
        status, _, _ = provider.post("/v1/chat/completions", chat_request())
        self.assertEqual(status, 200)
        self.assertGreaterEqual(time.monotonic() - before, 0.25)

    def test_reset_closes_abruptly(self) -> None:
        rules = [
            {"respond": {"chunks": [{"data": "x"}, {"data": "", "delay_ms": 200}], "end": "reset"}}
        ]
        provider = Provider(self, rules)
        sock = provider.raw()
        sock.sendall(post_bytes("/v1/chat/completions", chat_request()))
        received = b""
        while b"x" not in received:
            data = sock.recv(4096)
            self.assertNotEqual(data, b"", "closed cleanly before the chunk")
            received += data
        with self.assertRaises(ConnectionResetError):
            while sock.recv(4096):
                pass
        sock.close()


class RecordingTest(unittest.TestCase):
    def test_log_filters_library_headers_and_parses_body(self) -> None:
        provider = Provider(self)
        conn = provider.connect()
        conn.request(
            "POST",
            "/v1/chat/completions",
            body=json.dumps({"model": "m", "messages": []}),
            headers={
                "Accept": "*/*",
                "Authorization": "Bearer k",
                "X-Team": "companion",
                "Connection": "keep-alive",
                "Content-Type": "application/json",
            },
        )
        conn.getresponse().read()
        local_port = str(conn.sock.getsockname()[1])
        conn.request(
            "POST",
            "/v1/embeddings?x=1",
            body=b"not json \xff",
            headers={"Accept": "application/json"},
        )
        conn.getresponse().read()
        conn.request(
            "POST",
            "/v1/chat/completions",
            body=iter([b'{"model":', b'"chunked"}']),
            headers={"Content-Type": "application/json"},
            encode_chunked=True,
        )
        conn.getresponse().read()
        conn.close()

        first, second, third = provider.log()
        self.assertEqual(list(first), ["method", "path", "headers", "body", "conn"])
        self.assertEqual(first["method"], "POST")
        self.assertEqual(first["path"], "/v1/chat/completions")
        self.assertEqual(
            first["headers"],
            {
                "authorization": "Bearer k",
                "x-team": "companion",
                "content-type": "application/json",
                "accept-encoding": "identity",
            },
        )
        self.assertEqual(first["body"], {"model": "m", "messages": []})
        self.assertEqual(first["conn"], local_port)

        self.assertEqual(second["path"], "/v1/embeddings?x=1")
        self.assertEqual(second["headers"]["accept"], "application/json")
        self.assertEqual(second["body"], {"$text": "not json \ufffd"})

        self.assertEqual(third["body"], {"model": "chunked"})
        for entry in (first, second, third):
            for name in ("host", "content-length", "connection", "transfer-encoding"):
                self.assertNotIn(name, entry["headers"])

    def test_keep_alive_reuses_connection(self) -> None:
        provider = Provider(self)
        conn = provider.connect()
        for _ in range(2):
            conn.request("POST", "/v1/chat/completions", body=json.dumps(chat_request()))
            self.assertEqual(conn.getresponse().read()[:1], b"{")
        other = provider.connect()
        other.request("POST", "/v1/chat/completions", body=json.dumps(chat_request()))
        other.getresponse().read()
        conn.close()
        other.close()
        first, second, third = provider.log()
        self.assertEqual(first["conn"], second["conn"])
        self.assertNotEqual(first["conn"], third["conn"])

    def test_connect_tunnels_to_second_instance(self) -> None:
        proxy = Provider(self)
        target = Provider(self)
        conn = http.client.HTTPConnection("127.0.0.1", proxy.port, timeout=SOCKET_TIMEOUT)
        conn.set_tunnel("127.0.0.1", target.port)
        for content in ("one", "two"):
            conn.request(
                "POST", "/v1/chat/completions", body=json.dumps(chat_request(content=content))
            )
            resp = conn.getresponse()
            self.assertEqual(resp.status, 200)
            self.assertEqual(
                json.loads(resp.read())["choices"][0]["message"]["content"], "echo: " + content
            )
        conn.close()

        (connect,) = proxy.log()
        self.assertEqual(connect["method"], "CONNECT")
        self.assertEqual(connect["path"], f"127.0.0.1:{target.port}")
        self.assertEqual(connect["body"], {"$text": ""})
        self.assertNotIn("host", connect["headers"])
        served = target.log()
        self.assertEqual([e["body"]["messages"][0]["content"] for e in served], ["one", "two"])
        self.assertEqual(served[0]["conn"], served[1]["conn"])

        # A target nobody listens on is a 502, still recorded.
        dead = socket.socket()
        dead.bind(("127.0.0.1", 0))
        dead_port = dead.getsockname()[1]
        dead.close()
        conn = http.client.HTTPConnection("127.0.0.1", proxy.port, timeout=SOCKET_TIMEOUT)
        conn.set_tunnel("127.0.0.1", dead_port)
        with self.assertRaises(OSError):
            conn.request("POST", "/v1/chat/completions", body=b"{}")
        conn.close()
        self.assertEqual(proxy.log()[-1]["path"], f"127.0.0.1:{dead_port}")

    def test_absolute_form_records_full_url(self) -> None:
        rules = [{"match": {"path": "/v1/chat/completions"}, "respond": {"body": {"routed": True}}}]
        provider = Provider(self, rules)
        url = f"http://127.0.0.1:{provider.port}/v1/chat/completions"
        sock = provider.raw()
        stream = sock.makefile("rb")
        sock.sendall(post_bytes(url, chat_request()))
        status, headers = read_head(stream)
        self.assertEqual(status, "HTTP/1.1 200 OK")
        self.assertEqual(json.loads(stream.read(int(headers["content-length"]))), {"routed": True})
        # Served as its path: the default endpoint answers on the second request.
        sock.sendall(
            post_bytes(
                "http://example.invalid:80/v1/embeddings?q=1", {"input": ["a"], "model": "m"}
            )
        )
        status, headers = read_head(stream)
        self.assertEqual(status, "HTTP/1.1 200 OK")
        self.assertEqual(json.loads(stream.read(int(headers["content-length"])))["object"], "list")
        stream.close()
        sock.close()
        first, second = provider.log()
        self.assertEqual(first["path"], url)
        self.assertEqual(second["path"], "http://example.invalid:80/v1/embeddings?q=1")

    def test_connect_answered_by_a_rule_then_closed(self) -> None:
        rules = [
            {"match": {"path": "example.com:443"}, "respond": {"status": 200}},
            {"match": {"path": "example.com:8443"}, "respond": {"status": 407}},
            # A rule without a path never answers a CONNECT.
            {"match": {}, "times": 5, "respond": {"status": 500}},
        ]
        provider = Provider(self, rules)
        for target, status in (("example.com:443", "200 OK"), ("example.com:8443", "407 ")):
            sock = provider.raw()
            stream = sock.makefile("rb")
            sock.sendall(f"CONNECT {target} HTTP/1.1\r\nHost: {target}\r\n\r\n".encode())
            line, headers = read_head(stream)
            self.assertTrue(line.startswith("HTTP/1.1 " + status), line)
            self.assertEqual(headers["content-length"], "0")
            self.assertEqual(stream.read(), b"")  # closed: no tunnel follows
            stream.close()
            sock.close()
        # The third CONNECT matches no rule with its path, so it tunnels (here to nobody: 502).
        conn = http.client.HTTPConnection("127.0.0.1", provider.port, timeout=SOCKET_TIMEOUT)
        conn.set_tunnel("localhost", 1)
        with self.assertRaises(OSError):
            conn.request("GET", "/")
        conn.close()
        self.assertEqual(
            [(e["method"], e["path"]) for e in provider.log()],
            [
                ("CONNECT", "example.com:443"),
                ("CONNECT", "example.com:8443"),
                ("CONNECT", "localhost:1"),
            ],
        )

    def test_header_value_takes_a_query_parameter(self) -> None:
        rules = [
            {
                "match": {"path": "/r"},
                "times": 2,
                "respond": {
                    "status": 302,
                    "headers": {"location": "{{query:to}}/next", "x-missing": "[{{query:no}}]"},
                },
            }
        ]
        provider = Provider(self, rules)
        conn = provider.connect()
        conn.request("GET", "/r?to=http%3A%2F%2F127.0.0.1%3A9&x=1")
        resp = conn.getresponse()
        resp.read()
        self.assertEqual(resp.status, 302)
        self.assertEqual(resp.getheader("location"), "http://127.0.0.1:9/next")
        self.assertEqual(resp.getheader("x-missing"), "[]")
        conn.close()

    def test_texts_take_the_request_url(self) -> None:
        rules = [
            {"match": {"path": "/t"}, "respond": {"status": 401, "body_text": "no route {{url}}"}},
            {"match": {"path": "/c"}, "respond": {"chunks": [{"data": "at {{url}}", "repeat": 2}]}},
        ]
        provider = Provider(self, rules)
        origin = f"http://127.0.0.1:{provider.port}"
        conn = provider.connect()
        conn.request("POST", "/t?key=Q", body=b"{}")
        resp = conn.getresponse()
        self.assertEqual((resp.status, resp.read()), (401, f"no route {origin}/t?key=Q".encode()))
        conn.request("POST", "/c", body=b"{}")
        self.assertEqual(conn.getresponse().read(), f"at {origin}/cat {origin}/c".encode())
        conn.close()

    def test_head_gets_the_head_alone(self) -> None:
        rules = [
            {"match": {"path": "/h"}, "respond": {"status": 200, "body_text": "abc"}},
            {"match": {"path": "/c"}, "respond": {"chunks": [{"data": "x"}]}},
        ]
        provider = Provider(self, rules)
        sock = provider.raw()
        stream = sock.makefile("rb")
        for path, length in (("/h", "3"), ("/c", None), ("/nowhere", None)):
            sock.sendall(f"HEAD {path} HTTP/1.1\r\nHost: x\r\n\r\n".encode())
            status, headers = read_head(stream)
            self.assertEqual(status.split()[1], "404" if path == "/nowhere" else "200")
            if length is not None:
                self.assertEqual(headers["content-length"], length)
        # The connection is still in step: a POST after the three heads gets its own answer.
        sock.sendall(post_bytes("/h", {}))
        status, headers = read_head(stream)
        self.assertEqual(status.split()[1], "404")
        stream.read(int(headers["content-length"]))
        stream.close()
        sock.close()
        self.assertEqual(
            [(e["method"], e["path"]) for e in provider.log()],
            [("HEAD", "/h"), ("HEAD", "/c"), ("HEAD", "/nowhere"), ("POST", "/h")],
        )

    def test_unknown_route_and_bad_chat_body_are_errors(self) -> None:
        provider = Provider(self)
        status, headers, body = provider.post("/nowhere", {"a": 1})
        self.assertEqual(status, 404)
        self.assertEqual(headers["content-type"], "application/json")
        self.assertEqual(json.loads(body)["error"]["code"], 404)
        status, _, body = provider.post("/v1/chat/completions", b"[1]")
        self.assertEqual(status, 400)
        self.assertEqual(json.loads(body)["error"]["code"], 400)
        self.assertEqual([e["path"] for e in provider.log()], ["/nowhere", "/v1/chat/completions"])


class TlsTest(unittest.TestCase):
    def test_tls_mode_with_test_ca(self) -> None:
        provider = Provider(
            self,
            None,
            "--tls-cert",
            str(TESTDATA / "server.pem"),
            "--tls-key",
            str(TESTDATA / "server-key.pem"),
        )
        trusting = tls_context(cafile=str(TESTDATA / "ca.pem"))
        for host in ("127.0.0.1", "localhost"):
            conn = http.client.HTTPSConnection(
                host, provider.port, context=trusting, timeout=SOCKET_TIMEOUT
            )
            for _ in range(2):
                conn.request(
                    "POST", "/v1/chat/completions", body=json.dumps(chat_request(content=host))
                )
                resp = conn.getresponse()
                self.assertEqual(resp.status, 200)
                self.assertEqual(
                    json.loads(resp.read())["choices"][0]["message"]["content"], "echo: " + host
                )
            conn.close()

        # Without the test CA the handshake fails, and the server carries on.
        strangers = http.client.HTTPSConnection(
            "127.0.0.1", provider.port, context=tls_context(), timeout=SOCKET_TIMEOUT
        )
        with self.assertRaises(ssl.SSLCertVerificationError):
            strangers.request("POST", "/v1/chat/completions", body=b"{}")
        strangers.close()
        conn = http.client.HTTPSConnection(
            "127.0.0.1", provider.port, context=trusting, timeout=SOCKET_TIMEOUT
        )
        conn.request("POST", "/v1/chat/completions", body=json.dumps(chat_request()))
        self.assertEqual(conn.getresponse().status, 200)
        conn.close()
        self.assertEqual(len(provider.log()), 5)

    def test_tls_reset_and_close_end_the_tls_connection(self) -> None:
        rules = [
            {
                "match": {"body_contains": "reset"},
                "respond": {
                    "chunks": [{"data": "x"}, {"data": "", "delay_ms": 200}],
                    "end": "reset",
                },
            },
            {
                "match": {"body_contains": "close"},
                "respond": {"chunks": [{"data": "y"}], "end": "close"},
            },
        ]
        provider = Provider(
            self,
            rules,
            "--tls-cert",
            str(TESTDATA / "server.pem"),
            "--tls-key",
            str(TESTDATA / "server-key.pem"),
        )
        context = tls_context(cafile=str(TESTDATA / "ca.pem"))
        for word, chunk in (("reset", b"x"), ("close", b"y")):
            with socket.create_connection(
                ("127.0.0.1", provider.port), timeout=SOCKET_TIMEOUT
            ) as raw:
                with context.wrap_socket(raw, server_hostname="127.0.0.1") as tls:
                    tls.sendall(post_bytes("/v1/chat/completions", chat_request(content=word)))
                    stream = tls.makefile("rb")
                    read_head(stream)
                    self.assertEqual(read_chunk(stream), chunk)
                    # Whether a reset under TLS reads as an error or as the end of the data
                    # depends on the client's ssl module; either way no terminator arrives and
                    # the connection is over, not hanging.
                    try:
                        self.assertEqual(stream.read(), b"")
                    except ConnectionResetError:
                        self.assertEqual(word, "reset")
                    stream.close()


class LifetimeTest(unittest.TestCase):
    def test_an_orphan_exits_and_lets_go_of_the_pipes_it_inherited(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        log = str(Path(tmp.name) / "log.jsonl")
        # A parent that starts the fake, prints its pid and dies without stopping it, as a test
        # process that crashes does. The fake inherits the parent's stderr: the pipe read here.
        parent = textwrap.dedent(
            f"""
            import os, subprocess, sys
            fake = subprocess.Popen(
                [sys.executable, {str(SCRIPT)!r}, "--port", "0", "--log", {log!r}],
                stdout=subprocess.PIPE,
            )
            fake.stdout.readline()
            print(fake.pid, flush=True)
            os._exit(1)
            """
        )
        read_end, write_end = os.pipe()
        with os.fdopen(read_end, "rb") as stderr:
            process = subprocess.Popen(
                [sys.executable, "-c", parent], stdout=subprocess.PIPE, stderr=write_end, text=True
            )
            os.close(write_end)
            fake_pid = int(process.stdout.readline())
            process.stdout.close()
            process.wait()
            self.addCleanup(self.kill, fake_pid)
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                readable, _, _ = select.select([stderr], [], [], deadline - time.monotonic())
                if readable and not os.read(stderr.fileno(), 4096):
                    return
            self.fail("the orphaned fake still holds the stderr pipe after 5 s")

    @staticmethod
    def kill(pid: int) -> None:
        try:
            os.kill(pid, signal.SIGKILL)
        except ProcessLookupError:
            pass


# What tells the calls of a chat turn apart: the JSON their system prompts ask for.
EVALUATION_PROMPT = """严格只输出 JSON：
{"warmth": 2, "trust": {"grade": 0, "direction": "up"}, "patience": 2, "reason": "..."}"""
SUMMARY_PROMPT = """严格只输出 JSON：
{"clause": "..."}"""


def turn_request(system: str, content: str, stream: bool = False) -> dict:
    request = chat_request(content=content, stream=stream)
    request["messages"].insert(0, {"role": "system", "content": system})
    return request


def verdict_of(reply: str) -> dict:
    """The verdict as the engine reads it: the text itself, else its first `{...}` block."""
    try:
        return json.loads(reply)
    except ValueError:
        return json.loads(reply[reply.index("{") : reply.rindex("}") + 1])


class TurnTest(unittest.TestCase):
    """`--turn`: the answers a chat turn needs."""

    def setUp(self) -> None:
        self.provider = Provider(self, None, "--turn")

    def chat(self, request: dict) -> dict:
        status, _, body = self.provider.post("/api/v1/chat/completions", request)
        self.assertEqual(status, 200)
        return json.loads(body)

    def stream(self, request: dict) -> tuple[str, dict, str]:
        """The streamed text, the usage block and the raw body."""
        status, _, body = self.provider.post("/api/v1/chat/completions", request)
        self.assertEqual(status, 200)
        text = body.decode()
        events = [e.removeprefix("data: ") for e in text.split("\n\n") if e]
        self.assertEqual(events.pop(), "[DONE]")
        frames = [json.loads(e) for e in events]
        reply = "".join(f["choices"][0]["delta"].get("content", "") for f in frames)
        return reply, frames[-1]["usage"], text

    def test_streamed_reply_depends_on_the_conversation_alone(self) -> None:
        reply, usage, raw = self.stream(turn_request("[now] 14:05", "早上好", stream=True))
        self.assertTrue(reply)
        self.assertNotIn("echo: ", reply)
        self.assertEqual(
            self.stream(turn_request("[now] 14:05", "早上好", stream=True))[2], raw
        )
        # The clock and the nudge dice change the system prompt between two servers' equal turns.
        self.assertEqual(
            self.stream(turn_request("[now] 14:06", "早上好", stream=True))[:2], (reply, usage)
        )
        replies = {
            self.stream(turn_request("s", f"message {i}", stream=True))[0] for i in range(12)
        }
        self.assertGreater(len(replies), 4)

    def test_affinity_verdicts_fit_the_engine_and_some_move(self) -> None:
        moved = set()
        for i in range(24):
            request = turn_request(EVALUATION_PROMPT, f"对方：{i}")
            answer = self.chat(request)
            self.assertEqual(self.chat(request), answer)
            verdict = verdict_of(answer["choices"][0]["message"]["content"])
            self.assertEqual(
                set(verdict),
                {"warmth", "trust", "intrigue", "intimacy", "tension", "patience", "reason"},
            )
            for endpoint in ("warmth", "patience"):
                self.assertIn(verdict[endpoint], (1, 2, 3))
            grades = [verdict[axis] for axis in ("trust", "intrigue", "intimacy", "tension")]
            for grade in grades:
                self.assertEqual(set(grade), {"grade", "direction"})
                self.assertIn(grade["grade"], range(5))
                self.assertIn(grade["direction"], ("up", "down"))
            self.assertTrue(verdict["reason"])
            still = verdict["warmth"] == verdict["patience"] == 2
            moved.add(any(g["grade"] for g in grades) or not still)
        self.assertEqual(moved, {True, False})

    def test_feeling_summary_is_a_clause(self) -> None:
        answer = self.chat(turn_request(SUMMARY_PROMPT, "角色名：Aria"))
        clause = json.loads(answer["choices"][0]["message"]["content"])
        self.assertEqual(set(clause), {"clause"})
        self.assertTrue(clause["clause"].strip())

    def test_any_other_call_is_echoed(self) -> None:
        answer = self.chat(turn_request("s", "hello"))
        self.assertEqual(answer["choices"][0]["message"]["content"], "echo: hello")

    def test_log_keeps_the_raw_body(self) -> None:
        raw = b'{ "model":"m", "messages":[{"role":"user","content":"\xe4\xbd\xa0 1.50"}] }'
        self.provider.post("/api/v1/chat/completions", raw, {"X-Title": "t"})
        broken = b"\xff{"
        self.provider.post("/api/v1/chat/completions", broken)
        first, second = self.provider.log()
        self.assertEqual(first["raw"].encode("utf-8", "surrogateescape"), raw)
        self.assertEqual(first["headers"]["x-title"], "t")
        self.assertEqual(second["raw"].encode("utf-8", "surrogateescape"), broken)

    def test_embeddings_are_the_default_ones(self) -> None:
        request = {"model": "e", "input": ["用户：早"], "dimensions": 512}
        _, _, body = self.provider.post("/v1/embeddings", request)
        self.assertEqual(
            json.loads(body)["data"][0]["embedding"], expected_embedding("用户：早", 512)
        )


class StartTest(unittest.TestCase):
    def test_starts_where_no_name_can_be_looked_up(self) -> None:
        code = (
            "import runpy, socket, sys, time\n"
            "socket.getfqdn = lambda *_: time.sleep(60)\n"
            "sys.argv = sys.argv[1:]\n"
            "runpy.run_path(sys.argv[0], run_name='__main__')\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            command = [sys.executable, "-c", code, str(SCRIPT), "--port", "0"]
            command += ["--log", str(Path(tmp) / "log.jsonl")]
            with subprocess.Popen(command, stdout=subprocess.PIPE, text=True) as process:
                try:
                    ready, _, _ = select.select([process.stdout], [], [], SOCKET_TIMEOUT)
                    self.assertTrue(ready)
                    self.assertGreater(int(process.stdout.readline()), 0)
                finally:
                    process.kill()


if __name__ == "__main__":
    unittest.main()
