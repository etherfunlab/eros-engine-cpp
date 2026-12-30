# SPDX-License-Identifier: MIT
"""Turns on the user's own provider: one that is served, chains that fail with and without the
platform behind them, the primary that takes its turn, a redirect, headers of the user's that say
how long the request is, and requests that are refused.

The user's provider is the fake one at another path, which BYOK_ALLOW_PRIVATE_NETWORK lets the
servers reach. Its scripted errors repeat the credentials they were sent, so that the texts the
servers store and answer show what each of them leaves out.
"""

import dataclasses
import json

from scenarios.text_reply import EMBEDDING, EVALUATION, FRAMES, SUMMARY, post_processed
from steps import Calls, Http, Settle, Sql, Within

ZONE = "America/Chicago"  # Aria's clock, which the prompt's `[now]` line reads.

SECRET = "rig-byok-caller-0123456789abcdef0123456789abcdef"
KEY = "rig-end-user-key"
HEADER = "rig-end-user-organisation"

# What tells the calls apart: the platform's provider, the user's, and the user's that redirects.
PLATFORM = "/api/v1/chat/completions\n"
OWN = "/v1/chat/completions?key=rig-end-user-query\n"
MOVED = "/v1/moved\n"
FRAMED = "/v1/framed\n"

SERVED = "Is the loan desk open on Sundays"
FAILING = "Do you ever read the last page first"
RESCUED = "What did you shelve this morning"
REDIRECTED = "Does the back door still stick"
TURNS = "Which of you is it tonight"
FRAMING = "How long is the queue at the desk"

# Headers that frame a request, each of which reaches the provider whole or cut as upstream sends
# it. A length beyond the body is left out: the provider waits for the rest until the turn gives up.
LENGTHS = [
    {"Content-Length": "40"},
    {"Content-Length": "forty"},
    {"Transfer-Encoding": "chunked"},
    {"Transfer-Encoding": "gzip"},
    {"Transfer-Encoding": "chunked", "Content-Length": "40"},
]


def refuses(message: str, model: str) -> dict:
    """The user's provider answers a call with an error that holds all it was sent."""
    text = {"error": {"message": f"no {KEY} of {HEADER} at {{{{url}}}}", "code": KEY}}
    return {
        "match": {"model": model, "body_contains": message},
        "respond": {"status": 401, "body_text": json.dumps(text)},
    }


def breaks(message: str, model: str) -> dict:
    """The user's provider sends a few words, and then such an error."""
    frames = [
        {"id": "own-id", "model": model, "choices": [{"delta": {"content": "Hold on, "}}]},
        {"error": {"code": 500, "message": f"lost {KEY} of {HEADER} at {{{{url}}}}"}},
    ]
    return {
        "match": {"model": model, "body_contains": message},
        "respond": {"chunks": [{"data": f"data: {json.dumps(frame)}\n\n"} for frame in frames]},
    }


RULES = [
    refuses(FAILING, "own-a"),
    breaks(FAILING, "own-b"),
    refuses(RESCUED, "own-a"),
    breaks(RESCUED, "own-b"),
    {
        "match": {"path": "/v1/moved"},
        "times": 1 + len(LENGTHS),
        "respond": {"status": 307, "headers": {"location": OWN.strip()}},
    },
    {
        "match": {"path": FRAMED.strip()},
        "times": len(LENGTHS),
        "respond": {"status": 401, "body": {"error": {"message": "no"}}},
    },
    *(
        refuses(TURNS, model)
        for model in ("own-a", "own-b", "own-c", "own-a")  # One user's three, the other's one.
    ),
]


def block(path: str = OWN, **options) -> dict:
    provider = {
        "chat": "{provider}" + path.strip(),
        "api_key": KEY,
        "headers": {"x-organisation": HEADER},
    }
    return {"providers": {"mine": provider}, "model": "own-a@mine", **options}


def start(user: str) -> Http:
    return Http(
        f"{user}_start",
        "POST",
        "/comp/chat/start",
        {"genome_id": "{genome}"},
        user=user,
        save={"session": "session_id"},
    )


def send(name: str, user: str, message: str, byok: dict, **options) -> Http:
    options = {"headers": {"X-Byok-Caller-Secret": SECRET}, "status": 200, **options}
    return Http(
        name,
        "POST",
        "/comp/chat/{session}/message/stream",
        {"content": message, "client_msg_id": f"{name[-26:]:->26}", "byok": byok},
        user=user,
        **options,
    )


def settled(turns: int) -> tuple[str, ...]:
    """The queue takes a turn for done once it has sent a message, even one that was cut off."""
    return (
        f"SELECT count(*) = {turns} FROM engine.chat_turn_queue "
        "WHERE session_id = '{session}' AND status = 'done'",
    )


def served(user: str, message: str, byok: dict, own: int, platform: int, frames: tuple) -> list:
    """A turn that is answered after `own` calls of the user's provider and `platform` of the
    platform's. What follows a reply is the platform's either way, and the provider's verdict on
    these messages moves affinity."""
    turn = send(f"{user}_send", user, message, byok, frames=frames)
    return [
        start(user),
        turn,
        Settle(f"{user}_settled", until=post_processed(moves=True)),
        Within(f"{user}_in_time", since=f"{user}_start", seconds=60),
        Calls(
            f"{user}_calls",
            {OWN: own, PLATFORM: platform + 2, EVALUATION: 1, SUMMARY: 1, EMBEDDING: 3},
        ),
        dataclasses.replace(turn, name=f"{user}_replay"),
        Settle(f"{user}_replayed"),
        Calls(f"{user}_replay_calls", {"": 0}),
    ]


def unserved(user: str, message: str, byok: dict, calls: dict[str, int], frames: tuple) -> list:
    """A turn no model of the user's provider answers. The platform is not asked."""
    return [
        start(user),
        send(f"{user}_send", user, message, byok, frames=frames),
        Settle(f"{user}_settled", until=settled(1)),
        Calls(f"{user}_calls", {PLATFORM: 0, **calls}),
    ]


def takes_turns(user: str, models: tuple[str, ...]) -> list:
    """One failing turn for each of `models`, each of which the turn is to ask alone."""
    byok = block(model=["own-a@mine", "own-b@mine", "own-c@mine"], retry_depth=0)
    steps = [start(user)]
    for turn, model in enumerate(models, 1):
        name = f"{user}_{turn}"
        message = f"{TURNS}, {user} {turn}"
        steps += [
            send(f"{name}_send", user, message, byok, frames=("meta", "done", "error")),
            Settle(f"{name}_settled", until=settled(turn)),
            Calls(f"{name}_calls", {PLATFORM: 0, OWN: 1, f'"model":"{model}"': 1}),
        ]
    return steps


def framed(user: str) -> list:
    """A turn for each of `LENGTHS`, and after each one that has to arrive whole."""
    steps = [start(user)]
    for turn, headers in enumerate(LENGTHS, 1):
        name = f"{user}_{turn}"
        byok = block(FRAMED)
        byok["providers"]["mine"]["headers"] |= headers
        steps += [
            send(f"{name}_send", user, FRAMING, byok, frames=("meta", "done", "error")),
            Settle(f"{name}_settled", until=settled(2 * turn - 1)),
            Calls(f"{name}_calls", {PLATFORM: 0, FRAMED: 1}),
            send(f"{name}_next", user, FRAMING, block(MOVED), frames=("meta", "done", "error")),
            Settle(f"{name}_next_settled", until=settled(2 * turn)),
            # The recall of memories embeds the message too.
            Calls(f"{name}_next_calls", {PLATFORM: 0, MOVED: 1, EMBEDDING: 1, FRAMING: 2}),
        ]
    return steps


def refused(name: str, byok: dict, status: int = 400, **options) -> Http:
    return send(f"refused_{name}", "byok_refused", "Hello?", byok, status=status, **options)


def provider(**changes) -> dict:
    """`block` with a field of its provider replaced."""
    byok = block()
    byok["providers"]["mine"] |= changes
    return byok


REFUSED = [
    refused("without_the_secret", block(), 403, headers={}),
    refused("with_another_secret", block(), 403, headers={"X-Byok-Caller-Secret": SECRET + "0"}),
    refused("no_url", provider(chat="own")),
    refused("another_scheme", provider(chat="ftp://rig.invalid/v1")),
    refused("credentials_in_the_url", provider(chat="https://a:b@rig.invalid/v1")),
    refused("no_key", provider(api_key="")),
    refused("two_lines_of_key", provider(api_key="a\nb")),
    refused("a_reserved_header", provider(headers={"Authorization": "a"})),
    refused("a_header_name", provider(headers={"a b": "c"})),
    refused("model_of_no_provider", block(model="own-a")),
    refused("model_of_another_provider", block(model="own-a@theirs")),
    refused("no_model", block(model=[])),
    refused("model_without_weight", block(model={"own-a@mine": 0})),
    refused("fallback_of_no_provider", block(fallback="own-b")),
    refused("a_bad_pattern", block(output_regex=[{"pattern": "("}])),
    refused("a_growing_rule", block(output_regex=[{"pattern": "a", "replacement": "bb"}])),
]

BROKEN = ("meta", "done", "meta", "delta", "done")  # `own-a` refuses, and `own-b` breaks off.

STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    *served(
        "byok_served",
        SERVED,
        # The full stops of the reply, so that the rule leaves its mark on whatever it says.
        block(output_regex=[{"pattern": "[.。]", "replacement": ""}]),
        own=1,
        platform=0,
        frames=FRAMES,
    ),
    *unserved(
        "byok_failing",
        FAILING,
        block(fallback="own-b@mine"),
        {OWN: 2},
        (*BROKEN, "error"),
    ),
    *served(
        "byok_rescued",
        RESCUED,
        block(fallback=["own-b@mine"], fallback_to_platform=True),
        own=2,
        platform=1,
        frames=(*BROKEN, *FRAMES),
    ),
    *unserved(
        "byok_redirected", REDIRECTED, block(MOVED), {MOVED: 1, OWN: 0}, ("meta", "done", "error")
    ),
    *framed("byok_framed"),
    *takes_turns("byok_first", ("own-a", "own-b", "own-c")),
    *takes_turns("byok_second", ("own-a",)),
    start("byok_refused"),
    *REFUSED,
    Settle("refused"),
    Calls("refused_calls", {"": 0}),
    Sql(
        "refused_messages",
        "SELECT count(*) FROM engine.chat_messages WHERE session_id = '{session}'",
        want="0",
    ),
]
