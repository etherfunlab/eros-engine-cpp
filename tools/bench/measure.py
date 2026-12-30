#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Measures two or more executables of the engine, in turn, round after round.

    python3 tools/bench/measure.py <results> <executable.json>... [--rounds <n>] [--scale <x>]

Each `<executable.json>` is what describe.py writes. The results are `<results>/<name>.json` for
each executable and `<results>/context.json`; report.py makes the report of them.

Every round of every executable has a database of its own, `rig_<8 hex digits>` as in tools/rig,
migrated and seeded by the executable and dropped at the end, and a model provider of its own.
It goes through four parts, each on a newly started server: cold starts, latency, memory and
throughput. The requests are the same in every round.

`DATABASE_URL` and `PSQL` are as in tools/rig/run.sh; the user must also be allowed to CHECKPOINT.
`--scale` multiplies the number of sessions and starts, for a quick look.
"""

import argparse
import contextlib
import datetime
import http.client
import json
import os
import platform
import random
import resource
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "rig"))

import driver  # noqa: E402
import process  # noqa: E402
import provider as bench_provider  # noqa: E402
from tokens import bearer  # noqa: E402

SEED = 20261230
ROUNDS = 5
COLD_STARTS = 20
START_SECONDS = 60
QUIET_SECONDS = 1.0  # Without work, before the server counts as done.
QUIET_CPU = 0.01  # Processor seconds a server without work may still use in that time.
SETTLE_SECONDS = 120
OPEN_FILES = 8192

# Concurrency is the number of clients; each has one session at a time and no pause between turns.
LATENCY = {"clients": 32, "sessions": 32, "turns": 25, "warm_up_turns": 3, "pace_ms": 20}
MEMORY = {"clients": 256, "sessions": 256, "turns": 1, "pace_ms": 250, "stagger_seconds": 2}
THROUGHPUT = {"clients": 64, "sessions": 384, "turns": 10, "warm_up_turns": 3, "pace_ms": 0}
CEILING_REPEAT = 5  # How often the kept calls are replayed for the harness's own ceiling.

SENTENCES = (
    "今天下班路上突然下雨，没带伞。",
    "What are you reading at the moment?",
    "我在想周末要不要去看海。",
    "The coffee here is terrible, and I keep coming back.",
    "你昨天说的那件事，我后来又想了想。",
    "Tell me something you noticed today.",
    "刚把房间收拾完，累得不想动 😮‍💨",
    "I found an old photograph in a coat pocket.",
    "你那边现在几点？",
    "Nothing happened today, which was rather nice.",
)

# In a longer session the persona may leave a message unanswered, and a turn without a reply is not
# a turn to time.
NO_SILENCE = """
[tasks.pde_decision]
model = "deepseek/deepseek-v4-flash-0731"
ghosting = false
"""

ROWS = {
    "messages": "SELECT count(*) FROM engine.chat_messages",
    "turns done": "SELECT count(*) FROM engine.chat_turn_queue WHERE status = 'done'",
    "memories": "SELECT count(*) FROM engine.companion_memories",
    "affinity events": "SELECT count(*) FROM engine.companion_affinity_events",
    "model calls recorded": "SELECT count(*) FROM engine.llm_generations",
}


class BenchError(Exception):
    """The run cannot go on."""


def percentile(values: list[float], share: float) -> float:
    """The nearest-rank percentile: the least value that `share` percent of all are not above."""
    ordered = sorted(values)
    rank = -(-len(ordered) * share // 100)
    return ordered[max(int(rank), 1) - 1]


def most_open(answers: list[dict]) -> int:
    """How many streams were between their first and their last event at once."""
    edges = [(a["first"], 1) for a in answers] + [(a["last"], -1) for a in answers]
    most = now = 0
    for _, change in sorted(edges):
        now += change
        most = max(most, now)
    return most


# ─── Processes ──────────────────────────────────────────────────────────────────────────────────


def ask(port: int, method: str, path: str) -> bytes:
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    with contextlib.closing(connection):
        connection.request(method, path)
        return connection.getresponse().read()


class Provider:
    def __init__(self, keep: Path | None = None) -> None:
        command = [sys.executable, str(HERE / "provider.py")]
        self._process = subprocess.Popen(
            command + (["--keep", str(keep)] if keep else []), stdout=subprocess.PIPE
        )
        self.pid = self._process.pid
        self.port = int(self._process.stdout.readline())

    def pace(self, milliseconds: float) -> None:
        ask(self.port, "POST", f"/pace?ms={milliseconds}")

    def stats(self) -> dict:
        return json.loads(ask(self.port, "GET", "/stats"))

    def close(self) -> None:
        self._process.terminate()
        self._process.wait()
        self._process.stdout.close()


class Server:
    """One `serve` of an executable, and the most memory it was seen to hold."""

    def __init__(self, command: list[str], environment: dict[str, str], log) -> None:
        self.port = driver.free_port()
        bound = environment | {"BIND_ADDR": f"127.0.0.1:{self.port}"}
        began = time.monotonic()
        self._process = subprocess.Popen(
            [*command, "serve"], env=bound, cwd="/", stdout=log, stderr=subprocess.STDOUT
        )
        self.pid = self._process.pid
        self.start_seconds = self._wait_for_health(began)
        self.idle_bytes = process.resident_bytes(self.pid)
        self._peak = 0
        self._stopped = threading.Event()
        self._watcher = threading.Thread(target=self._watch, daemon=True)
        self._watcher.start()

    def _wait_for_health(self, began: float) -> float:
        request = b"GET /healthz HTTP/1.1\r\nhost: 127.0.0.1\r\nconnection: close\r\n\r\n"
        while time.monotonic() - began < START_SECONDS:
            if self._process.poll() is not None:
                raise BenchError("the server ended before it answered")
            try:
                with socket.create_connection(("127.0.0.1", self.port), timeout=5) as sock:
                    sock.sendall(request)
                    if sock.recv(4096).startswith(b"HTTP/1.1 200 "):
                        return time.monotonic() - began
            except OSError:
                pass
            time.sleep(0.0005)
        raise BenchError(f"the server did not answer within {START_SECONDS} s")

    def _watch(self) -> None:
        while not self._stopped.wait(0.05):
            with contextlib.suppress(OSError, ValueError):
                self._peak = max(self._peak, process.peak_resident_bytes(self.pid))

    def peak_bytes(self) -> int:
        return max(self._peak, process.peak_resident_bytes(self.pid))

    def close(self) -> None:
        self._stopped.set()
        self._watcher.join()
        self._process.terminate()
        try:
            self._process.wait(timeout=driver.STOP_SECONDS)
        except subprocess.TimeoutExpired:
            self._process.kill()
            self._process.wait()


def load(plan: dict) -> dict:
    """Runs the load generator on `plan` in a process of its own."""
    with tempfile.TemporaryDirectory() as scratch:
        asked, given = Path(scratch, "plan.json"), Path(scratch, "result.json")
        asked.write_text(json.dumps(plan), "utf-8")
        subprocess.run([sys.executable, str(HERE / "load.py"), str(asked), str(given)], check=True)
        return json.loads(given.read_text("utf-8"))


def settled(server: Server, provider: Provider) -> float:
    """Waits until the server has done its background work, and gives the time it was done."""
    deadline = time.monotonic() + SETTLE_SECONDS
    calls, cpu, since = None, 0.0, 0.0
    while True:
        now = time.monotonic()
        if now > deadline:
            raise BenchError(f"the server was not done after {SETTLE_SECONDS} s")
        stats, used = provider.stats(), process.cpu_seconds(server.pid)
        if stats["active"] or stats["calls"] != calls or used - cpu > QUIET_CPU:
            calls, cpu, since = stats["calls"], used, now
        elif now - since >= QUIET_SECONDS:
            return since
        time.sleep(0.02)


# ─── The parts of a round ───────────────────────────────────────────────────────────────────────


class Round:
    def __init__(self, command, database: driver.Database, provider: Provider, log, scale) -> None:
        self.command = command
        self.database = database
        self.provider = provider
        self.log = log
        self.scale = scale
        origin = f"http://127.0.0.1:{provider.port}"
        self.config = Path(log.name).with_name("model_config.toml")
        text = (HERE.parent / "rig" / "rig.toml").read_text("utf-8")
        text = text.replace("http://provider.invalid", origin) + NO_SILENCE
        self.config.write_text(text, "utf-8")
        kept = {name: os.environ[name] for name in ("PATH", "HOME", "TMPDIR") if name in os.environ}
        self.environment = (
            kept
            | driver.ENVIRONMENT
            | {"DATABASE_URL": database.url, "MODEL_CONFIG_PATH": str(self.config)}
        )

    def prepare(self) -> None:
        for arguments in (["migrate"], ["seed-personas", str(driver.PERSONAS)]):
            done = subprocess.run(
                [*self.command, *arguments],
                env=self.environment,
                cwd="/",
                stdout=self.log,
                stderr=subprocess.STDOUT,
                check=False,
            )
            if done.returncode != 0:
                raise BenchError(f"{arguments[0]} exited {done.returncode}")
        # A commit does not wait for the disk, whose speed on a shared runner is anyone's guess.
        self.database.value(f"ALTER DATABASE {self.database.name} SET synchronous_commit = off")
        self.genome = self.database.value(
            "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'"
        )

    @contextlib.contextmanager
    def server(self, pace_ms: float = 0):
        self.provider.pace(pace_ms)
        self.database.value("CHECKPOINT")
        with contextlib.closing(Server(self.command, self.environment, self.log)) as server:
            yield server

    def scaled(self, count: int) -> int:
        return max(1, round(count * self.scale))

    def cold_starts(self) -> dict:
        taken = []
        for _ in range(self.scaled(COLD_STARTS)):
            with self.server() as server:
                taken.append(server.start_seconds)
        return {"seconds": taken}

    def scripts(self, server: Server, part: str, sessions: int, turns: int) -> list[list[dict]]:
        """Opens the sessions, each a new user's, and gives the turns to be sent in them."""
        dice = random.Random(f"{SEED}/{part}")
        json_type = {"content-type": "application/json"}
        headers = [
            json_type | {"authorization": bearer(f"bench-{part}-{index}")}
            for index in range(sessions)
        ]
        start = {
            "method": "POST",
            "path": "/comp/chat/start",
            "body": json.dumps({"genome_id": self.genome}),
        }
        opened = load(
            {
                "port": server.port,
                "clients": min(16, sessions),
                "scripts": [[start | {"headers": sent}] for sent in headers],
                "keep": True,
            }
        )
        scripts = []
        for index, [answer] in enumerate(opened["scripts"]):
            if answer["status"] != 200:
                raise BenchError(f"a session was refused: {answer['status']} {answer['body']}")
            session = json.loads(answer["body"])["session_id"]
            script = []
            for turn in range(turns):
                said = " ".join(dice.sample(SENTENCES, dice.randint(1, 3)))
                body = {
                    "content": f"{said} ({index + 1}.{turn + 1})",
                    "client_msg_id": f"bench-{part}-{index:05}-{turn:05}".ljust(26, "-"),
                }
                script.append(
                    {
                        "method": "POST",
                        "path": f"/comp/chat/{session}/message/stream",
                        "headers": headers[index],
                        "body": json.dumps(body, ensure_ascii=False),
                        "last": '"type":"final"',
                    }
                )
            scripts.append(script)
        return scripts

    def turns(self, server: Server, scripts: list[list[dict]], clients: int, **plan) -> dict:
        """Sends the turns and checks that each was answered in full."""
        done = load({"port": server.port, "clients": clients, "scripts": scripts} | plan)
        # `meta`, a `delta` for each chunk, `done` and `final`.
        least = bench_provider.CHUNKS + 3
        for answer in (answer for script in done["scripts"] for answer in script):
            if answer["status"] != 200 or answer["last"] is None or answer["events"] != least:
                raise BenchError(f"a turn was not answered in full: {answer}")
        return done

    def warm_up(self, server: Server, part: str, workload: dict) -> None:
        scripts = self.scripts(
            server, f"{part}-warm", workload["clients"], workload["warm_up_turns"]
        )
        self.turns(server, scripts, workload["clients"])

    def latency(self) -> dict:
        """Two passes with sessions of their own: clients as they come, and on Linux clients that
        acknowledge every packet at once."""
        with self.server(LATENCY["pace_ms"]) as server:
            self.warm_up(server, "l", LATENCY)
            measured = self.paced_turns(server, "l")
            if hasattr(socket, "TCP_QUICKACK"):
                measured["quick_ack"] = self.paced_turns(server, "q", quick_ack=True)
        return measured

    def paced_turns(self, server: Server, part: str, **plan) -> dict:
        clients = LATENCY["clients"]
        scripts = self.scripts(server, part, clients, self.scaled(LATENCY["turns"]))
        settled(server, self.provider)
        stream = bench_provider.CHUNKS * LATENCY["pace_ms"] / 1000
        provider = process.cpu_seconds(self.provider.pid)
        done = self.turns(server, scripts, clients, stagger=stream, **plan)
        provider = process.cpu_seconds(self.provider.pid) - provider
        settled(server, self.provider)
        return times(done) | {"provider_cpu": provider}

    def memory(self) -> dict:
        sessions = self.scaled(MEMORY["sessions"])
        with self.server(MEMORY["pace_ms"]) as server:
            idle = server.idle_bytes
            scripts = self.scripts(server, "m", sessions, MEMORY["turns"])
            done = self.turns(server, scripts, sessions, stagger=MEMORY["stagger_seconds"])
            peak = server.peak_bytes()
            settled(server, self.provider)
            after = process.resident_bytes(server.pid)
        answers = [answer for script in done["scripts"] for answer in script]
        return {
            "idle_bytes": idle,
            "peak_bytes": peak,
            "after_bytes": after,
            "open_at_once": most_open(answers),
        }

    def throughput(self) -> dict:
        with self.server(THROUGHPUT["pace_ms"]) as server:
            self.warm_up(server, "t", THROUGHPUT)
            sessions = self.scaled(THROUGHPUT["sessions"])
            scripts = self.scripts(server, "t", sessions, THROUGHPUT["turns"])
            settled(server, self.provider)
            before_bytes = process.resident_bytes(server.pid)
            calls = sum(self.provider.stats()["calls"].values())
            pids = {"server_cpu": server.pid, "provider_cpu": self.provider.pid}
            cpu = {name: -process.cpu_seconds(pid) for name, pid in pids.items()}
            database = -process.named_cpu_seconds("postgres")
            done = self.turns(server, scripts, min(THROUGHPUT["clients"], sessions))
            quiet = settled(server, self.provider)
            for name, pid in pids.items():
                cpu[name] += process.cpu_seconds(pid)
            database += process.named_cpu_seconds("postgres")
            return {
                "turns": sessions * THROUGHPUT["turns"],
                "seconds": done["ended"] - done["began"],
                "settled_seconds": max(quiet, done["ended"]) - done["began"],
                "calls": sum(self.provider.stats()["calls"].values()) - calls,
                "load_cpu": done["cpu"],
                "database_cpu": database,
                "before_bytes": before_bytes,
                "after_bytes": process.resident_bytes(server.pid),
                "peak_bytes": server.peak_bytes(),
            } | cpu


def times(done: dict) -> dict:
    """The seconds from each request to its first and to its last event."""
    answers = [answer for script in done["scripts"] for answer in script]
    return {
        "first_seconds": [answer["first"] - answer["sent"] for answer in answers],
        "last_seconds": [answer["last"] - answer["sent"] for answer in answers],
        "seconds": done["ended"] - done["began"],
        "load_cpu": done["cpu"],
    }


def one_round(results: Path, executable: dict, number: int, scale: float) -> dict:
    where = results / "logs" / f"{executable['name']}-{number}"
    where.mkdir(parents=True)
    with (
        (where / "server.log").open("wb") as log,
        driver.Database(os.environ["DATABASE_URL"]) as database,
        contextlib.closing(Provider(results / "calls.jsonl")) as provider,
    ):
        it = Round(executable["command"], database, provider, log, scale)
        it.prepare()
        measured = {
            "cold_start": it.cold_starts(),
            "latency": it.latency(),
            "memory": it.memory(),
            "throughput": it.throughput(),
        }
        rows = {name: int(database.value(query)) for name, query in ROWS.items()}
        measured["work"] = {"provider_calls": provider.stats()["calls"], "rows": rows}
        measured["log_bytes"] = log.tell()
    return measured


# ─── The harness itself, and where it ran ───────────────────────────────────────────────────────


def harness_alone(results: Path) -> dict:
    """The load generator against the provider, with the calls a server made: as fast as the two
    go together, and the times of a paced stream with no server between them."""
    calls = [json.loads(line) for line in (results / "calls.jsonl").read_text("utf-8").splitlines()]
    requests = [
        {"method": "POST", "path": call["path"], "body": call["body"], "last": "data: [DONE]"}
        for call in calls
    ]
    streams = [request for request in requests if '"stream":true' in request["body"]]
    clients, pace = LATENCY["clients"], LATENCY["pace_ms"]
    with contextlib.closing(Provider()) as provider:
        scripts = [[request] for request in requests]
        plan = {"port": provider.port, "clients": THROUGHPUT["clients"], "scripts": scripts}
        fast = load(plan | {"repeat": CEILING_REPEAT})
        answers = [answer for script in fast["scripts"] for answer in script]
        if any(answer["status"] != 200 for answer in answers):
            raise BenchError("the provider refused a call it had answered before")
        provider.pace(pace)
        scripts = [streams[index::clients][:10] for index in range(clients)]
        plan = {"port": provider.port, "clients": clients, "scripts": scripts}
        paced = load(plan | {"stagger": bench_provider.CHUNKS * pace / 1000})
    return {
        "calls": len(answers),
        "calls_per_second": len(answers) / (fast["ended"] - fast["began"]),
        "paced": times(paced),
    }


def output(*command: str) -> str:
    return subprocess.run(command, capture_output=True, text=True, check=False).stdout.strip()


def machine() -> dict:
    if process.DARWIN:
        model = output("sysctl", "-n", "machdep.cpu.brand_string")
        memory = int(output("sysctl", "-n", "hw.memsize"))
        system = f"macOS {platform.mac_ver()[0]}"
    else:
        lines = output("lscpu").splitlines()
        model = next((line.split(":")[1].strip() for line in lines if "Model name" in line), "?")
        memory = os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES")
        system = platform.freedesktop_os_release()["PRETTY_NAME"]
    return {
        "system": system,
        "architecture": platform.machine(),
        "processor": model,
        "processors": os.cpu_count(),
        "memory_bytes": memory,
        "runner": os.environ.get("BENCH_RUNNER", "not a hosted runner"),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Measures executables of the engine in turn.")
    parser.add_argument("results", type=Path)
    parser.add_argument("executables", type=Path, nargs="+")
    parser.add_argument("--rounds", type=int, default=ROUNDS)
    parser.add_argument("--scale", type=float, default=1.0)
    args = parser.parse_args()
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
    hard = resource.getrlimit(resource.RLIMIT_NOFILE)[1]
    files = OPEN_FILES if hard == resource.RLIM_INFINITY else min(OPEN_FILES, hard)
    resource.setrlimit(resource.RLIMIT_NOFILE, (files, hard))
    results = args.results.resolve()
    results.mkdir(parents=True)

    executables = [json.loads(path.read_text("utf-8")) for path in args.executables]
    measured = {executable["name"]: [] for executable in executables}
    began = datetime.datetime.now(datetime.timezone.utc)
    for number in range(1, args.rounds + 1):
        for executable in executables:
            name = executable["name"]
            done = one_round(results, executable, number, args.scale)
            measured[name].append(done)
            speed = done["throughput"]["turns"] / done["throughput"]["seconds"]
            first, last = (done["latency"][key] for key in ("first_seconds", "last_seconds"))
            print(
                f"round {number} {name}: {speed:.1f} turns/s, "
                f"first p50 {percentile(first, 50) * 1000:.2f} ms, "
                f"last p50 {percentile(last, 50) * 1000:.2f} ms, "
                f"peak {done['memory']['peak_bytes'] / 2**20:.1f} MiB",
                flush=True,
            )
    for executable in executables:
        whole = {"executable": executable, "rounds": measured[executable["name"]]}
        (results / f"{executable['name']}.json").write_text(json.dumps(whole), "utf-8")
    version = driver.psql(os.environ["DATABASE_URL"], "SHOW server_version;").strip()
    context = {
        "date": began.date().isoformat(),
        "minutes": (datetime.datetime.now(datetime.timezone.utc) - began).total_seconds() / 60,
        "machine": machine(),
        "postgres": version,
        "upstream": (driver.REPO / "UPSTREAM").read_text("utf-8").strip(),
        "commit": os.environ.get("BENCH_COMMIT")
        or output("git", "-C", str(HERE), "rev-parse", "HEAD"),
        "run": os.environ.get("BENCH_RUN", ""),
        "scale": args.scale,
        "chunks": bench_provider.CHUNKS,
        "cold_starts": COLD_STARTS,
        "latency": LATENCY,
        "memory": MEMORY,
        "throughput": THROUGHPUT,
        "harness": harness_alone(results),
    }
    (results / "context.json").write_text(json.dumps(context), "utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
