# SPDX-License-Identifier: MIT
"""Two turns whose provider breaks off after the first words: once with the first model only, so
that the first fallback answers, and once with every model of the chain.
"""

import dataclasses
import json

from scenarios.text_reply import EMBEDDING, EVALUATION, REPLY, SUMMARY, post_processed
from steps import Calls, Http, Settle, Sql, Within

ZONE = "America/Chicago"  # Aria's clock, which the prompt's `[now]` line reads.

MODELS = (  # The chain of `chat_companion` in rig.toml.
    "deepseek/deepseek-v4-flash-0731",
    "thedrummer/cydonia-24b-v4.1",
    "z-ai/glm-4.7-flash",
)
PHRASE = "wait what?"  # What the engine says when no model answers.
SAVED = "Did the rain reach the reading room"
LOST = "Which shelf do you keep for yourself"


def breaks_off(message: str, model: str, number: int) -> dict:
    """The provider's rule for the first call to `model` with `message`: a few words, and then
    the connection closes in the middle of the response."""
    generation = f"fake-gen-{number:016x}"
    frames = [
        {"id": generation, "model": model, "choices": [{"delta": {"content": words}}]}
        for words in ("Hold on, ", "I was abo")
    ]
    return {
        "match": {
            "path": "/api/v1/chat/completions",
            "model": model,
            "body_contains": message,
        },
        "respond": {
            "headers": {"x-generation-id": generation},
            "chunks": [{"data": f"data: {json.dumps(frame)}\n\n"} for frame in frames],
            "end": "close",
        },
    }


RULES = [
    breaks_off(SAVED, MODELS[0], 1),
    *(breaks_off(LOST, model, number) for number, model in enumerate(MODELS, 2)),
]


def run(user: str, message: str, broken: int, moves: bool) -> list:
    """One turn of which the first `broken` models break off. `moves` is as in text_reply."""
    send = Http(
        f"{user}_send",
        "POST",
        "/comp/chat/{session}/message/stream",
        {"content": message, "client_msg_id": f"rig-broken-stream-{user:->10}"},
        user=user,
        status=200,
        # A message for each broken stream, and one that ends the turn.
        frames=("meta", "delta", "done") * (broken + 1) + ("final",),
    )
    replies = min(broken + 1, len(MODELS))
    messages = "FROM engine.chat_messages WHERE session_id = '{session}'"
    return [
        Http(
            f"{user}_start",
            "POST",
            "/comp/chat/start",
            {"genome_id": "{genome}"},
            user=user,
            save={"session": "session_id"},
        ),
        send,
        Settle(f"{user}_settled", until=post_processed(moves)),
        Within(f"{user}_in_time", since=f"{user}_start", seconds=60),
        Calls(
            f"{user}_calls",
            {
                REPLY: replies,
                EVALUATION: 1,
                SUMMARY: int(moves),
                EMBEDDING: 3,
                "": replies + 1 + moves + 3,
            },
        ),
        Sql(f"{user}_broken", f"SELECT count(*) {messages} AND truncated", want=str(broken)),
        Sql(
            f"{user}_answered",
            f"SELECT count(*) {messages} AND role = 'assistant' AND NOT truncated",
            want="1",
        ),
        # The broken messages are stored too, and replayed with the last.
        dataclasses.replace(send, name=f"{user}_replay"),
        Settle(f"{user}_replayed"),
        Calls(f"{user}_replay_calls", {"": 0}),
    ]


STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    # The engine draws one of ten when no model answers; both servers are to draw the same.
    Sql(
        "one_phrase",
        f"UPDATE engine.error_handling_config SET payload = '[\"{PHRASE}\"]' "
        "WHERE kind = 'chat_stream_failure_fallback_phrases' RETURNING true",
        want="t",
    ),
    *run("saved", SAVED, broken=1, moves=True),
    *run("lost", LOST, broken=3, moves=False),
]
