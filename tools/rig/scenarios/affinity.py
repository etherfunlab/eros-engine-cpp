# SPDX-License-Identifier: MIT
"""The frontend's affinity routes over seeded rows: the latest event of a session and the wait for
the next one, a session's affinity, and the pages of a user's affinities.

Nothing here runs a turn. Affinity decays by the minutes since its row was last updated, and the two
servers read it minutes apart. So a row's time is ahead of the clock, for no decay, or so long ago
that everything has decayed as far as it does.
"""

import base64

from steps import Calls, Http, Settle, Sql, Within

ZONE = "UTC"
USER, LISTED, OTHER = "affinity", "affinity_list", "affinity_other"


def uid(kind: str, number: int) -> str:
    """A fixed id: `kind` is four hex digits."""
    return f"00000000-0000-4000-{kind}-{number:012d}"


NOBODY = uid("9fff", 0)
PARENT, DATE, UNTOLD = (uid("9a00", number) for number in range(1, 4))
AFFINITY = uid("9b00", 1)
FIRST = uid("9c00", 1)
MESSAGE, ASK = uid("9d00", 1), uid("9d00", 2)
AHEAD = "2126-12-01T10:00:00.250Z"
AGO = "2020-01-01T00:00:00Z"


def get(name: str, path: str, user: str | None = USER, status: int = 200, **options) -> Http:
    return Http(name, "GET", path, user=user, status=status, **options)


# ─── Events ─────────────────────────────────────────────────────────────────────────────────────


def event(number: int, kind: str, minute: int, **columns: str) -> str:
    """An event of `AFFINITY`; the values of `columns` are SQL."""
    values = {
        "id": f"'{uid('9c00', number)}'",
        "affinity_id": f"'{AFFINITY}'",
        "event_type": f"'{kind}'",
        "created_at": f"'2026-12-01T10:{minute:02d}:00Z'",
        "effective_deltas": """'{"warmth": 0, "trust": 0.25}'""",
        **columns,
    }
    names, row = ", ".join(values), ", ".join(values.values())
    return f"INSERT INTO engine.companion_affinity_events ({names}) VALUES ({row});\n"


EVENTS = f"/bff/v1/comp/affinity/{PARENT}/event"

SESSIONS = f"""
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('{PARENT}', '{{user:{USER}}}', '{{instance}}', 'text'),
  ('{DATE}', '{{user:{USER}}}', '{{instance}}', 'activity'),
  ('{UNTOLD}', '{{user:{USER}}}', '{{instance}}', 'voice');
INSERT INTO engine.activities (session_id, sub_session_id, duration, place, content)
VALUES ('{PARENT}', '{DATE}', 'mid', 'park', 'walk');
INSERT INTO engine.companion_affinity (id, session_id, user_id, instance_id, updated_at)
VALUES ('{AFFINITY}', '{PARENT}', '{{user:{USER}}}', '{{instance}}', '{AHEAD}');
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES
  ('{MESSAGE}', '{PARENT}', 'user', 'x', '2026-12-01T10:00:00Z'),
  ('{ASK}', '{DATE}', 'assistant', 'ask', '2026-12-01T10:00:00Z');
"""

WHOLE = event(
    4,
    "gift",
    4,
    effective_deltas="""'{"tension": -0.1, "patience": 1, "trust": 0.30000000000000004}'""",
    effective_line_deltas="""'{"bond": 0.15, "chemistry": -0.05, "other": 1}'""",
    label_changes="""'{"bond": {"from": "friend", "to": "close_friend"}, "chemistry": null}'""",
    state_after="""'{"warmth": 0.5, "bond_tier": 2, "a": [null, "好"], "updated_at": "x"}'""",
    user_message_id=f"'{MESSAGE}'",
)

# What each column may hold, readable or not, as SQL.
COLUMNS = {
    "effective_deltas": {
        "strings": """'{"warmth": "1"}'""",
        "null_axis": """'{"warmth": null}'""",
        "empty": "'{}'",
        "array": "'[1, 2.5, 0, 0, 0, -1]'",
        "short_array": "'[1]'",
        "long_array": "'[1, 2, 3, 4, 5, 6, 7]'",
        "number": "'5'",
        "json_null": "'null'",
        "large": """'{"warmth": 123456789012345678901234567890, "trust": 1e-7}'""",
    },
    "effective_line_deltas": {
        "half": """'{"bond": 1}'""",
        "array": "'[1, 2]'",
        "short_array": "'[1]'",
        "strings": """'{"bond": "1", "chemistry": 0}'""",
        "json_null": "'null'",
    },
    "label_changes": {
        "empty": "'{}'",
        "chemistry": """'{"chemistry": {"from": "stranger", "to": "spark"}}'""",
        "half": """'{"bond": {"from": "friend"}}'""",
        "arrays": """'[["a", "b"]]'""",
        "number": "'5'",
        "json_null": "'null'",
    },
    "state_after": {"json_null": "'null'", "number": "'0.10'", "text": """'"x"'"""},
}


def held(name: str, query: str, **options) -> Http:
    return get(name, f"{EVENTS}?{query}", **options)


POLLS = [
    get("no_event", EVENTS),
    held("no_event_no_wait", f"after={NOBODY}&wait=0"),
    held("no_event_at_the_limit", f"after={NOBODY}&wait=300"),
    held("first_event", f"after={NOBODY}&wait=20000", during=event(1, "message", 1)),
    Within("first_event_in_time", since="first_event", seconds=15),
    Sql("no_turns", event(2, "time_decay", 2) + event(3, "activity", 3)),
    get("latest", EVENTS),
    get("latest_with_wait_alone", f"{EVENTS}?wait=20000"),
    held("same_no_wait", f"after={FIRST}&wait=0"),
    held("same_at_the_limit", f"after={FIRST}&wait=300"),
    held("older_baseline", f"after={NOBODY}&wait=20000"),
    held("next_event", f"after={FIRST}&wait=20000", during=WHOLE),
    # Without a `wait` it is held ten seconds; this one is woken before.
    held("next_ghost", f"after={uid('9c00', 4)}", during=event(5, "ghost", 5)),
    held(
        "unreadable",
        f"after={uid('9c00', 5)}&wait=20000",
        during=event(6, "proactive", 6, effective_deltas="NULL"),
    ),
    Within("held_in_time", since="older_baseline", seconds=20),
    Sql(
        "tie",
        f"DELETE FROM engine.companion_affinity_events WHERE id = '{uid('9c00', 6)}';\n"
        + event(7, "message", 5),
    ),
    get("one_instant", EVENTS),
    Sql(
        "drop_later",
        "DELETE FROM engine.companion_affinity_events "
        f"WHERE id IN ('{uid('9c00', 5)}', '{uid('9c00', 7)}')",
    ),
]

VARIANTS = [
    step
    for column, values in COLUMNS.items()
    for name, value in values.items()
    for step in (
        Sql(
            f"set_{column}_{name}",
            "BEGIN; "
            f"DELETE FROM engine.companion_affinity_events WHERE id = '{uid('9c00', 4)}';\n"
            + WHOLE
            + f"UPDATE engine.companion_affinity_events SET {column} = {value} "
            f"WHERE id = '{uid('9c00', 4)}'; COMMIT",
        ),
        get(f"{column}_{name}", EVENTS),
    )
]


def choice(
    number: int, session: str, kind: str, status: str, asked_at: str, message: str = "NULL"
) -> str:
    return (
        "INSERT INTO engine.life_choices (id, session_id, kind, status, asked_at, message_id) "
        f"VALUES ('{uid('9e00', number)}', '{session}', '{kind}', '{status}', '{asked_at}', "
        f"{message});\n"
    )


CHOICES = [
    Sql(
        "over",
        choice(1, PARENT, "confess", "pending", "2026-12-01T10:00:00Z")
        + choice(2, PARENT, "propose", "accepted", "2126-12-01T10:00:00Z"),
    ),
    get("no_choice", EVENTS),
    Sql("asked", choice(3, PARENT, "eat_together", "pending", "2126-12-01T10:00:00.5Z")),
    get("a_choice", EVENTS),
    # A date shows its parent's event with its own choice, and has no affinity.
    get("date_event", f"/bff/v1/comp/affinity/{DATE}/event"),
    Sql(
        "asked_on_the_date",
        choice(4, DATE, "bathe_together", "pending", "2126-12-02T10:00:00Z", f"'{ASK}'"),
    ),
    get("date_choice", f"/bff/v1/comp/affinity/{DATE}/event"),
    get("date_value", f"/bff/v1/comp/affinity/{DATE}"),
    get("untold_event", f"/bff/v1/comp/affinity/{UNTOLD}/event"),
    get("untold_value", f"/bff/v1/comp/affinity/{UNTOLD}"),
]

# ─── Values ─────────────────────────────────────────────────────────────────────────────────────

VALUE = f"/bff/v1/comp/affinity/{PARENT}"
# Trust, intrigue, intimacy, tension, the judge's two levels and the columns besides.
VALUES = {
    "zero": (0, 0, 0, 0, 2, 2, {}),
    "warm": (0.9, 0.7, 0.8, 0.65, 3, 3, {"relationship_status": "'partner'"}),
    "one": (1, 1, 1, 1, 3, 1, {"relationship_status": "'engaged'"}),
    "middle": (0.31, 0.33, 0.12, 0.4, 1, 2, {"relationship_status": "'dating'"}),
    "uneven": (0.1, 0.7, -0.2, 0.6, 2, 3, {"relationship_status": "'fwb'"}),
    "cold": (-0.4, -0.35, -0.2, -0.1, 1, 1, {"relationship_status": "'ex'"}),
    "floor": (-0.5, -0.5, -0.5, -0.5, 1, 1, {"relationship_status": "'peer'"}),
    "at_war": (0.5, 0.4, 0.3, 0.2, 2, 1, {"cold_war_since": "'2026-12-01T10:00:00Z'"}),
    "ghosts": (0.2, 0.1, 0.3, 0.1, 2, 2, {"ghost_streak": 2, "total_ghosts": 7}),
    "situation": (0.3, 0.3, 0.7, 0.7, 2, 2, {"relationship_status": "'situationship'"}),
}


def value_row(numbers: tuple, updated_at: str) -> str:
    trust, intrigue, intimacy, tension, warmth_grade, patience_grade, more = numbers
    columns = {
        "trust": trust,
        "intrigue": intrigue,
        "intimacy": intimacy,
        "tension": tension,
        "warmth_grade": warmth_grade,
        "patience_grade": patience_grade,
        "relationship_status": "'none'",
        "cold_war_since": "NULL",
        "ghost_streak": 0,
        "total_ghosts": 0,
        "updated_at": f"'{updated_at}'",
        **more,
    }
    sets = ", ".join(f"{name} = {value}" for name, value in columns.items())
    return f"UPDATE engine.companion_affinity SET {sets} WHERE id = '{AFFINITY}'"


CURRENT = [
    step
    for name, numbers in VALUES.items()
    for when, updated_at in (("ahead", AHEAD), ("long_ago", AGO))
    for step in (
        Sql(f"set_{name}_{when}", value_row(numbers, updated_at)),
        get(f"value_{name}_{when}", VALUE),
    )
]

# ─── The list ───────────────────────────────────────────────────────────────────────────────────

LIST = f"/bff/v1/comp/affinities/{{user:{LISTED}}}"
BYOC = uid("9a20", 1)
# Rows 3 to 5 were updated at one instant; row 6 is the BYOC instance's.
TIMES = [
    "2020-01-01T00:00:00Z",
    "2020-01-02T00:00:00.000001Z",
    "2020-01-03T00:00:00.5Z",
    "2020-01-03T00:00:00.5Z",
    "2020-01-03T00:00:00.5Z",
    "2126-12-01T10:00:00Z",
]
ROWS = "".join(
    f"INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES "
    f"('{uid('9a10', number)}', '{{user:{LISTED}}}', '{instance}', 'text');\n"
    f"INSERT INTO engine.companion_affinity (session_id, user_id, instance_id, trust, updated_at) "
    f"SELECT id, user_id, instance_id, {number / 10}, '{time}' "
    f"FROM engine.chat_sessions WHERE id = '{uid('9a10', number)}';\n"
    for number, time in enumerate(TIMES, 1)
    for instance in ((BYOC if number == 6 else "{listed_instance}"),)
)


def cursor(text: str) -> str:
    return base64.urlsafe_b64encode(text.encode("latin-1")).rstrip(b"=").decode()


POSITION = f"2020-01-03T00:00:00.500+00:00|{uid('9a10', 4)}"
AT = "2020-01-03T00:00:00+00:00"
CURSORS = {
    "good": cursor(POSITION),
    "of_a_row_that_is_gone": cursor(f"2020-01-02T12:00:00Z|{NOBODY}"),
    "other_offset": cursor(f"2020-01-03T05:30:00.500+05:30|{uid('9a10', 4)}"),
    "a_space": cursor(f"2020-01-03 00:00:00Z|{NOBODY}"),
    "lower_case": cursor(f"2020-01-03t00:00:00z|{NOBODY}"),
    "nanoseconds": cursor(f"2020-01-02T00:00:00.000001499Z|{NOBODY}"),
    "leap_second": cursor(f"2016-12-31T23:59:60Z|{NOBODY}"),
    "bare_id": cursor(f"{AT}|{NOBODY.replace('-', '')}"),
    "braces": cursor(f"{AT}|{{{NOBODY}}}"),
    "empty": "",
    "not_base64": "!!!",
    "padded": base64.urlsafe_b64encode(f"{AT}|{NOBODY}xx".encode()).decode(),
    "standard_alphabet": base64.b64encode(b"\xfb\xff\xfe").decode().replace("+", "%2B"),
    "loose_last_bits": "AB",
    "no_bar": cursor(AT),
    "two_bars": cursor(f"{AT}|{NOBODY}|"),
    "no_id": cursor(f"{AT}|"),
    "bad_id": cursor(f"{AT}|x"),
    "no_time": cursor(f"|{NOBODY}"),
    "a_date": cursor(f"2020-01-03|{NOBODY}"),
    "no_offset": cursor(f"2020-01-03T00:00:00|{NOBODY}"),
    "relaxed_time": cursor(f"2020-1-3T0:0:0Z|{NOBODY}"),
    "offset_without_colon": cursor(f"2020-01-03T00:00:00+0000|{NOBODY}"),
    "space_before": cursor(f" {AT}|{NOBODY}"),
    "not_utf8": cursor(f"{AT}\xff|{NOBODY}"),
}

PAGES = [
    get("list_empty", LIST, user=LISTED),
    Http(
        "list_start",
        "POST",
        "/comp/chat/start",
        {"genome_id": "{genome}"},
        user=LISTED,
        save={"listed_instance": "instance_id"},
        status=200,
    ),
    Sql(
        "list_rows",
        "INSERT INTO engine.persona_instances (id, owner_uid, byoc_key) VALUES "
        f"('{BYOC}', '{{user:{LISTED}}}', decode(repeat('9a', 32), 'hex'));\n" + ROWS,
    ),
    get("list_all", LIST, user=LISTED),
    *(
        get(f"list_limit_{limit}", f"{LIST}?limit={limit}", user=LISTED)
        for limit in (-1, 0, 5, 6, 201)
    ),
    *(
        get(
            f"list_by_{limit}_page_{page}",
            f"{LIST}?limit={limit}" + ("&cursor={cursor}" if page else ""),
            user=LISTED,
            save={"cursor": "next_cursor"},
        )
        for limit, count in ((1, 6), (2, 3))
        for page in range(count)
    ),
    *(
        Http(f"cursor_{name}", "GET", f"{LIST}?limit=2&cursor={value}", user=LISTED)
        for name, value in CURSORS.items()
    ),
    get("list_of_another", f"{LIST}?cursor=!", status=403),
    get("list_of_nobody", LIST, user=None, status=401),
]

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
    Sql("sessions", SESSIONS),
    *POLLS,
    get("whole_event", EVENTS),
    *VARIANTS,
    *CHOICES,
    *CURRENT,
    *(
        get(f"{name}_{kind}", path, user=user, status=status)
        for kind, user, status in (("another", OTHER, 403), ("nobody", None, 401))
        for name, path in (("event", f"{EVENTS}?after={NOBODY}"), ("value", VALUE))
    ),
    get("event_unknown", f"/bff/v1/comp/affinity/{NOBODY}/event?after={NOBODY}", status=404),
    get("value_unknown", f"/bff/v1/comp/affinity/{NOBODY}", status=404),
    *PAGES,
    Settle("read"),
    Calls("no_calls", {"": 0}),
]
