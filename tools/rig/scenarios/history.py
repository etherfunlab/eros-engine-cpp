# SPDX-License-Identifier: MIT
"""Both history routes over seeded sessions: a row for each thing an entry can carry, a group's
rows with their members' reactions, and pages by offset and by cursor.

Nothing here runs a turn. The rows have fixed ids and times; what the clock decides (a pending
choice, a date under way) is at least an hour from changing.
"""

import json

from steps import Calls, Http, Settle, Sql

ZONE = "UTC"
USER = "history"


def uid(kind: str, number: int) -> str:
    """A fixed id: `kind` is four hex digits."""
    return f"00000000-0000-4000-{kind}-{number:012d}"


MARKS, GROUP, SHEET, SUB = (uid("8a00", number) for number in range(1, 5))
SUB_ENDED, SUB_SETTLED, FOREIGN = (uid("8a00", number) for number in range(5, 8))


def text(value: object) -> str:
    """An SQL literal; anything but a string or None goes in as JSON."""
    if value is None:
        return "NULL"
    if not isinstance(value, str):
        value = json.dumps(value, ensure_ascii=False)
    return "'" + value.replace("'", "''") + "'"


def message(session: str, number: int, second: int, role: str, metadata=None, **columns) -> str:
    values = {
        "id": uid(session[19:23], 1000 * int(session[-1]) + number),
        "session_id": session,
        "role": role,
        "content": f"row {number}",
        "sent_at": f"2026-12-01T10:{second // 60:02d}:{second % 60:02d}Z",
        "metadata": metadata,
        **columns,
    }
    names = ", ".join(values)
    row = ", ".join(text(value) for value in values.values())
    return f"INSERT INTO engine.chat_messages ({names}) VALUES ({row});\n"


# What a user's row may hold under `action`; the last ones do not parse.
ACTIONS = [
    {"type": "kiss"},
    {"type": "kiss", "response": "accept"},
    {"type": "hug", "response": "refuse"},
    {"type": "kiss", "response": None},
    {"type": "give", "item": "alcohol", "quantity": 2, "name": "red wine", "response": "accept"},
    {"type": "gift", "kind": "clothing", "name": "帽子"},
    {"type": "gift", "kind": "item", "name": 'a "lamp"'},
    {"type": "tip", "amount_usd": 5},
    {"type": "tip", "amount_usd": 0.1, "response": "accept"},
    {"type": "ask_for_dance", "style": "tango"},
    {"type": "dance_together", "style": "waltz", "response": "accept"},
    {"type": "hotpot_together"},
    {"type": "propose", "response": "refuse"},
    {"type": "date", "duration": "mid", "place": "pier", "content": "walk"},
    {"type": "ask_wear", "name": "a red scarf"},
    {"type": "ask_wear_accessory", "accessory": "hat"},
    {"type": "sex_together", "name": "act", "active": "user", "response": "accept"},
    {"type": "sex_together", "name": None, "remain_clothing": True},
    {
        "type": "sex_together",
        "name": "act",
        "fkk": True,
        "remain_clothing": {"active": {"custom": "socks"}, "passive": "half_naked"},
    },
    {"response": "accept", "extra": [1], "type": "kiss"},
    {"type": "wave"},
    {"type": "kiss", "response": "maybe"},
    {"type": "tip", "amount_usd": "5"},
    {},
    "kiss",
    ["kiss"],
    5,
]

OCCASIONS = [
    "holiday",
    "birthday",
    "first_meet",
    "returning",
    "just_opened",
    "check_in",
    "event",
    "life_choice",
    "cold_war",
    "unheard_of",
    7,
]


def mark(number: int, role: str, metadata=None, **columns) -> str:
    return message(MARKS, number, number, role, metadata, **columns)


FIRST = uid("8a00", 1001)
MARKED = "".join(
    [
        mark(1, "user", content='你好 "x" \\ \t', client_msg_id="history-1", channel="voice"),
        mark(2, "assistant", user_message_id=FIRST, sent_at="2026-12-01T10:00:02.120Z"),
        mark(3, "user", read_at="2026-12-01T11:00:00Z", sent_at="2026-12-01T10:00:03.000004Z"),
        mark(4, "assistant", {"image": None}, channel="product_qa"),
        mark(5, "assistant", {"image": {"image_ref": "previous"}}),
        mark(6, "assistant", {"image": False}, read_at="2026-12-01T11:00:00.5Z"),
        mark(7, "user", {"reply_to_message_id": FIRST}),
        mark(8, "user", {"reply_to_message_id": FIRST.replace("-", "")}),
        mark(9, "user", {"reply_to_message_id": "x"}),
        mark(10, "user", {"reply_to_message_id": 5}),
        mark(11, "assistant", [], reaction="👍", reacted_at="2026-12-01T11:00:00Z"),
        mark(12, "user", {"action": None}),
        mark(13, "assistant"),  # A pending choice.
        mark(14, "assistant"),  # One nobody answered.
        mark(15, "assistant"),  # An accepted one.
        mark(16, "assistant"),  # A declined one.
        mark(17, "user"),  # A date under way.
        mark(18, "user"),  # One that is over.
        mark(19, "user"),  # One that is settled.
        *(mark(20 + n, "user", {"action": action}) for n, action in enumerate(ACTIONS)),
        *(
            mark(20 + len(ACTIONS) + n, "assistant", {"proactive": occasion})
            for n, occasion in enumerate(OCCASIONS)
        ),
    ]
)
ROWS = 19 + len(ACTIONS) + len(OCCASIONS)


def at(number: int) -> str:
    return text(uid("8a00", 1000 + number))


SEED = f"""
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('{MARKS}', '{{user:history}}', '{{instance}}', 'text'),
  ('{SHEET}', '{{user:history}}', '{{instance}}', 'text'),
  ('{SUB}', '{{user:history}}', '{{instance}}', 'activity'),
  ('{SUB_ENDED}', '{{user:history}}', '{{instance}}', 'activity'),
  ('{SUB_SETTLED}', '{{user:history}}', '{{instance}}', 'activity'),
  ('{FOREIGN}', '{{user:history}}', '{{instance}}', 'voice'),
  ('{GROUP}', '{{user:history}}', NULL, 'group');
{MARKED}
INSERT INTO engine.life_choices
  (session_id, kind, status, asked_at, resolved_at, message_id) VALUES
  ('{MARKS}', 'confess', 'pending', '2126-12-01T10:00:13Z', NULL, {at(13)}),
  ('{MARKS}', 'propose', 'pending', '2026-12-01T10:00:14Z', NULL, {at(14)}),
  ('{MARKS}', 'eat_together', 'accepted', '2026-12-01T10:00:15Z', '2026-12-01T10:05:00Z',
   {at(15)}),
  ('{MARKS}', 'confess', 'declined', '2026-12-01T10:00:16Z', '2026-12-01T10:06:00.25Z',
   {at(16)});
INSERT INTO engine.persona_events
  (id, instance_id, session_id, event_key, kind, started_at, ends_at) VALUES
  ('{uid("8b00", 1)}', '{{instance}}', '{MARKS}', 'rig:1', 'on_a_date',
   '2026-12-01T10:00:17Z', '2126-12-01T10:00:17Z'),
  ('{uid("8b00", 2)}', '{{instance}}', '{MARKS}', 'rig:2', 'on_a_date',
   '2026-12-01T10:00:18Z', '2026-12-01T12:00:18Z');
INSERT INTO engine.activities
  (id, session_id, sub_session_id, message_id, event_id, duration, place, content, settled_at)
VALUES
  ('{uid("8c00", 1)}', '{MARKS}', '{SUB}', {at(17)}, '{uid("8b00", 1)}', 'short', 'pier', 'walk',
   NULL),
  ('{uid("8c00", 2)}', '{MARKS}', '{SUB_ENDED}', {at(18)}, '{uid("8b00", 2)}', 'mid', '咖啡馆',
   'tea', NULL),
  ('{uid("8c00", 3)}', '{MARKS}', '{SUB_SETTLED}', {at(19)}, NULL, 'mid', 'park', 'run',
   '2026-12-02T00:00:00Z');
INSERT INTO engine.companion_affinity (id, session_id, user_id, instance_id)
VALUES ('{uid("8d00", 1)}', '{MARKS}', '{{user:history}}', '{{instance}}');
INSERT INTO engine.companion_affinity_events
  (affinity_id, event_type, context, effective_deltas, effective_line_deltas, label_changes)
VALUES ('{uid("8d00", 1)}', 'activity', '{{"activity_id": "{uid("8c00", 3)}"}}',
  '{{"warmth": 0.1, "trust": 0.25, "intrigue": 0, "intimacy": 0, "patience": 0, "tension": -0.1}}',
  '{{"bond": 0.175, "chemistry": 0}}', '{{"bond": {{"from": "acquaintance", "to": "friend"}}}}');
"""

# Rows of a group: the user's, each member's and one nobody reacted to.
GROUPED = "".join(
    [
        message(GROUP, 1, 1, "user"),
        message(GROUP, 2, 2, "assistant", speaker_session_id=MARKS),
        message(GROUP, 3, 3, "assistant", speaker_session_id=FOREIGN),
        message(GROUP, 4, 4, "user", reaction="🎉", reacted_at="2026-12-01T11:00:00Z"),
        "INSERT INTO engine.chat_message_reactions "
        "(message_id, member_session_id, emoji, reacted_at) VALUES "
        f"('{uid('8a00', 2001)}', '{FOREIGN}', '👍', '2026-12-01T10:00:09Z'), "
        f"('{uid('8a00', 2001)}', '{MARKS}', '🎉', '2026-12-01T10:00:08.5Z'), "
        f"('{uid('8a00', 2002)}', NULL, '❤️', '2026-12-01T10:00:07Z'), "
        f"('{uid('8a00', 2002)}', '{FOREIGN}', '👍', '2026-12-01T10:00:06Z');\n",
    ]
)

# Twelve rows, of which 4 to 6 were sent at the same instant. The canonical route leaves the order
# of such rows open, so no page of it holds them; the slim one goes by the id.
SHEETED = "".join(
    message(SHEET, number, {5: 4, 6: 4}.get(number, number), "user")
    for number in range(1, 13)
) + message(FOREIGN, 1, 1, "user")


def get(name: str, path: str, user: str | None = USER, status: int = 200) -> Http:
    return Http(name, "GET", path, user=user, status=status)


def both(name: str, path: str, user: str | None = USER, status: int = 200) -> list[Http]:
    """The same request to the canonical route and to the slim one."""
    return [
        get(f"{name}_canonical", f"/comp{path}", user, status),
        get(f"{name}_slim", f"/bff/v1/comp{path}", user, status),
    ]


def sheet(number: int) -> str:
    return uid("8a00", 3000 + number)


STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    Http(
        "start",
        "POST",
        "/comp/chat/start",
        {"genome_id": "{genome}"},
        user=USER,
        save={"instance": "instance_id"},
        status=200,
    ),
    Sql("seed", SEED),
    Sql("seed_group", GROUPED),
    Sql("seed_sheet", SHEETED),
    *(
        step
        for offset in range(0, ROWS, 25)
        for step in both(f"marks_{offset}", f"/chat/{MARKS}/history?limit=25&offset={offset}")
    ),
    *both("group", f"/chat/{GROUP}/history"),
    *(
        step
        for limit in (-1, 0, 1, 50, 51)
        for step in both(f"limit_{limit}", f"/chat/{MARKS}/history?limit={limit}")
    ),
    *both("default_limit", f"/chat/{MARKS}/history"),
    *(
        step
        for offset in (-5, 11, 12, 1000)
        for step in both(f"offset_{offset}", f"/chat/{SHEET}/history?limit=2&offset={offset}")
    ),
    *(
        get(
            f"{cursor}_{number}_by_{limit}",
            f"/bff/v1/comp/chat/{SHEET}/history?{cursor}={sheet(number)}&limit={limit}",
        )
        for cursor in ("before", "after", "around")
        for number in (1, 5, 12)
        for limit in (1, 2, 5)
    ),
    # A cursor leaves the offset unread.
    get("cursor_and_offset", f"/bff/v1/comp/chat/{SHEET}/history?before={sheet(9)}&offset=3"),
    get(
        "two_cursors",
        f"/bff/v1/comp/chat/{SHEET}/history?before={sheet(9)}&after={sheet(1)}",
        status=400,
    ),
    get(
        "foreign_cursor",
        f"/bff/v1/comp/chat/{SHEET}/history?around={uid('8a00', 7001)}",
        status=404,
    ),
    get(
        "unknown_cursor",
        f"/bff/v1/comp/chat/{SHEET}/history?after={uid('8a00', 9999)}",
        status=404,
    ),
    get("bad_cursor", f"/bff/v1/comp/chat/{SHEET}/history?after=x", status=400),
    *both("another_user", f"/chat/{SHEET}/history", user="history_other", status=403),
    *both("nobody", f"/chat/{SHEET}/history", user=None, status=401),
    Settle("read"),
    Calls("no_calls", {"": 0}),
    Sql(
        "all_seeded",
        f"SELECT count(*) FROM engine.chat_messages WHERE session_id = '{MARKS}'",
        want=str(ROWS),
    ),
]
