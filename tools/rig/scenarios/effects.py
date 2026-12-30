# SPDX-License-Identifier: MIT
"""What is at work on a persona: substances, needs, events, her period, and when that changes.

Nothing here runs a turn. The rows have fixed times: they lie long ago, where every need is at
rest, or in the next century, where nothing has begun to change.
"""

import json

from steps import Calls, Http, Restart, Settle, Sql

ZONE = "UTC"

# Needs are the LLM judge's, so they show only where it is configured.
SECTIONS = """
[tasks.pde_decision]
model = "rig/never-asked"
filter_prompt = "Decide."
"""


def uid(kind: str, number: int) -> str:
    """A fixed id: `kind` is four hex digits."""
    return f"00000000-0000-4000-{kind}-{number:012d}"


def row(number: int, sent_at: str, metadata: object) -> str:
    """A user's message to her, the words of it aside."""
    value = json.dumps(metadata, ensure_ascii=False)
    return (
        "INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, metadata) "
        f"VALUES ('{uid('8f10', number)}', '{{session}}', 'user', '', '{sent_at}', '{value}');\n"
    )


def give(item: str, quantity: int, **more) -> dict:
    action = {"type": "give", "item": item, "quantity": quantity, "response": "accept", **more}
    return {"action": action}


def event(kind: str, start: str, end: str, message: int | None = None) -> str:
    asked = f"'{uid('8f10', message)}'" if message else "NULL"
    return (
        "INSERT INTO engine.persona_events "
        "(instance_id, session_id, event_key, kind, started_at, ends_at, message_id) VALUES "
        f"('{{instance}}', '{{session}}', 'rig:{kind}', '{kind}', '{start}', '{end}', {asked});\n"
    )


def scene(user: str, rows: str, genome: str = "genome") -> list:
    return [
        Http(
            f"{user}_start",
            "POST",
            "/comp/chat/start",
            {"genome_id": f"{{{genome}}}"},
            user=user,
            save={"session": "session_id", "instance": "instance_id"},
            status=200,
        ),
        *([Sql(f"{user}_seed", rows)] if rows else []),
        Http(user, "GET", "/v2/comp/session/{session}/effects", user=user, status=200),
    ]


LOW = {"needs": {"social": "low", "emotional": "low", "outing": "high", "indulgence": "low"}}
WORDS = {"action": {"type": "custom_together", "text": "放风筝", "response": "accept"}}
PAST, FUTURE = "2026-12-01T10:0{}:00Z", "2126-12-01T10:0{}:00Z"

SCENES = [
    *scene("effects_none", ""),
    *scene(
        "effects_substances",
        row(1, PAST.format(1), give("alcohol", 3, name='威士忌 "12"'))
        + row(2, PAST.format(2), {})
        + row(3, PAST.format(3), give("cigarette", 1))
        + row(4, PAST.format(4), give("coffee", 2)),
    ),
    *scene("effects_rested", row(11, PAST.format(1), LOW)),
    *scene("effects_rated", row(21, FUTURE.format(1), LOW)),
    *scene("effects_hooked", row(31, FUTURE.format(1), LOW), genome="hooked"),
    *scene(
        "effects_events",
        row(41, PAST.format(1), WORDS)
        + event("custom_together", PAST.format(2), FUTURE.format(5), 41)
        + event("business_trip", PAST.format(3), FUTURE.format(4)),
    ),
    *scene(
        "effects_shopping",
        event("out_shopping", PAST.format(1), FUTURE.format(1)),
    ),
    *scene(
        "effects_shopping_man",
        event("out_shopping", PAST.format(1), FUTURE.format(1)),
        genome="man",
    ),
    *scene("effects_period", event("period", PAST.format(1), FUTURE.format(1))),
]

STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    Sql("man", "SELECT id FROM engine.persona_genomes WHERE name = 'Kenji'", save="man"),
    Sql(
        "hooked",
        "INSERT INTO engine.persona_genomes (id, name, system_prompt, art_metadata) VALUES "
        f"('{uid('8f20', 1)}', 'Hooked', 'p', "
        """'{"gender": "female", "smoking": true, "alcoholic": true}') RETURNING id""",
        save="hooked",
    ),
    Restart("judge", sections=SECTIONS),
    *SCENES,
    Settle("read"),
    Calls("no_calls", {"": 0}),
    Restart("plain"),
    Http(
        "without_the_judge",
        "GET",
        "/v2/comp/session/{session}/effects",
        user="effects_period",
        status=200,
    ),
]
