# SPDX-License-Identifier: MIT
"""A user's own facts, fact groups and memories: paged through, and deleted one at a time.

The rows have fixed ids and times. What a deletion leaves is compared through the tables: the
tombstones, and the profile that is due for a rebuild.
"""

from steps import Calls, Http, Settle, Sql

ZONE = "UTC"
USER, OTHER = "rows", "rows_other"


def uid(kind: str, number: int) -> str:
    """A fixed id: `kind` is four hex digits."""
    return f"00000000-0000-4000-{kind}-{number:012d}"


NOBODY = uid("afff", 0)
SESSION, SESSION_OF_ANOTHER = uid("aa00", 1), uid("aa00", 2)


def fact(
    number: int,
    group: int,
    occurrences: int,
    sessions: int,
    second: int,
    evidence: str = "explicit_statement",
    user: str = USER,
) -> str:
    columns = (
        "id, user_id, content, category, domain, evidence_type, temporality, persistence, "
        "confidence, occurrences, session_count, first_seen_at, last_seen_at, group_id"
    )
    return (
        f"INSERT INTO engine.human_facts ({columns}) VALUES ('{uid('ab00', number)}', "
        f"'{{user:{user}}}', 'fact {number} \"茶\"', 'preference', 'hobby', '{evidence}', "
        f"'current', 'stable', 'high', {occurrences}, {sessions}, "
        f"'2026-12-01T10:00:{second:02d}.5Z', '2026-12-02T10:00:{60 - number:02d}Z', "
        f"'{uid('ac00', group)}');\n"
    )


ROLEPLAY = "roleplay_expression"
# Groups of one and of three; 4 to 6, and with them the groups 3 and 4, were first seen at once.
FACTS = "".join(
    [
        fact(1, 1, 1, 1, 1),
        fact(2, 1, 4, 1, 2),
        fact(3, 2, 3, 1, 3),
        fact(4, 1, 4, 1, 4),
        fact(5, 3, 2, 2, 4, ROLEPLAY),
        fact(6, 4, 1, 1, 4),
        fact(7, 5, 1, 1, 5, ROLEPLAY),
        fact(8, 5, 1, 1, 6, ROLEPLAY),
        fact(9, 6, 1, 1, 7, user=OTHER),
    ]
)


def memory(
    number: int,
    second: int,
    instance: str = "NULL",
    category: str = "'fact'",
    metadata: str = "NULL",
    user: str = USER,
) -> str:
    session = SESSION if user == USER else SESSION_OF_ANOTHER
    return (
        "INSERT INTO engine.companion_memories "
        "(id, session_id, user_id, instance_id, content, embedding, category, metadata, "
        f"created_at) SELECT '{uid('ad00', number)}', '{session}', '{{user:{user}}}', {instance}, "
        f"'memory {number}', array_fill(0.5::real, ARRAY[512])::vector, {category}, {metadata}, "
        f"'2026-12-01T10:00:{second:02d}Z';\n"
    )


MEMORIES = "".join(
    [
        memory(1, 1, metadata="""'{"b": 1.50, "a": [null, "好"]}'"""),
        memory(2, 2, metadata="'null'"),
        memory(3, 2, category="'preference'"),
        memory(4, 2),
        memory(5, 5),
        memory(6, 6, category="NULL"),  # A raw turn.
        memory(7, 7, instance="'{instance}'"),  # The relationship's.
        memory(8, 8, user=OTHER),
    ]
)

SEED = (
    "INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES "
    f"('{SESSION}', '{{user:{USER}}}', '{{instance}}', 'text'), "
    f"('{SESSION_OF_ANOTHER}', '{{user:{OTHER}}}', '{{instance}}', 'text');\n" + FACTS + MEMORIES
)

LISTS = {"facts": "facts", "groups": "fact-groups", "memories": "memories"}


def path(rows: str, row: str | None = None, user: str = USER) -> str:
    return f"/v2/comp/user/{{user:{user}}}/{LISTS[rows]}" + (f"/{row}" if row else "")


def get(name: str, rows: str, query: str = "", user: str | None = USER, **options) -> Http:
    return Http(name, "GET", path(rows) + (f"?{query}" if query else ""), user=user, **options)


def delete(name: str, rows: str, row: str, status: int, user: str | None = USER) -> Http:
    return Http(name, "DELETE", path(rows, row), user=user, status=status)


def before(time: str, row: str) -> str:
    return f"before=2026-12-01T10:00:{time}Z&before_id={row}"


# Each position a page can end at, and some no row has.
FACT_SECONDS = (1, 2, 3, 4, 4, 4, 5, 6)
POSITIONS = {
    "facts": [
        *((f"{second:02d}.500", uid("ab00", n)) for n, second in enumerate(FACT_SECONDS, 1)),
        ("04.500", NOBODY),
        ("04.500", uid("0000", 0)),
        ("04.499999999", NOBODY),
    ],
    "groups": [
        *((f"{second:02d}.500", uid("ac00", n)) for n, second in enumerate((1, 3, 4, 4, 5), 1)),
        ("04.500", NOBODY),
    ],
    "memories": [
        *((f"{second:02d}", uid("ad00", n)) for n, second in enumerate((1, 2, 2, 2, 5), 1)),
        ("02", NOBODY),
    ],
}

QUERIES = {
    "limit_negative": "limit=-1",
    "limit_none": "limit=0",
    "limit_two": "limit=2",
    "limit_many": "limit=501",
    "limit_exact": "limit=8",
    "limit_word": "limit=x",
    "time_alone": "before=2026-12-01T10:00:00Z",
    "id_alone": f"before_id={NOBODY}",
    "time_empty": f"before=&before_id={NOBODY}",
    "time_word": "before=yesterday",
    "time_a_date": "before=2026-12-01",
    "time_relaxed": f"before=2026-12-1T10:0:4Z&before_id={NOBODY}",
    "time_plus_as_a_space": f"before=2026-12-01T10:00:04+00:00&before_id={NOBODY}",
    "time_offset": f"before=2026-12-01T18:00:04%2B08:00&before_id={NOBODY}",
    "id_word": "before=2026-12-01T10:00:00Z&before_id=x",
}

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
    *(get(f"{rows}_none", rows, status=200) for rows in LISTS),
    Sql("seed", SEED),
    *(get(f"{rows}_all", rows, status=200) for rows in LISTS),
    *(
        get(f"{rows}_after_{number}", rows, f"limit=2&{before(*position)}", status=200)
        for rows, positions in POSITIONS.items()
        for number, position in enumerate(positions)
    ),
    *(get(f"{rows}_{name}", rows, query) for rows in LISTS for name, query in QUERIES.items()),
    *(get(f"{rows}_another", rows, "before_id=" + NOBODY, OTHER, status=403) for rows in LISTS),
    *(get(f"{rows}_nobody", rows, user=None, status=401) for rows in LISTS),
    # What is not the user's to delete, or is not there.
    delete("fact_unknown", "facts", NOBODY, 404),
    delete("fact_of_another", "facts", uid("ab00", 9), 404),
    delete("group_unknown", "groups", NOBODY, 404),
    delete("group_of_another", "groups", uid("ac00", 6), 404),
    delete("memory_unknown", "memories", NOBODY, 404),
    delete("memory_of_another", "memories", uid("ad00", 8), 404),
    delete("memory_raw", "memories", uid("ad00", 6), 404),
    delete("memory_of_the_relationship", "memories", uid("ad00", 7), 404),
    *(
        delete(f"{rows}_delete_{kind}", rows, uid(ids, 1), status, user)
        for rows, ids in (("facts", "ab00"), ("groups", "ac00"), ("memories", "ad00"))
        for kind, user, status in (("another", OTHER, 403), ("nobody", None, 401))
    ),
    Sql(
        "nothing_is_due",
        f"SELECT count(*) FROM engine.human_profile_state WHERE user_id = '{{user:{USER}}}'",
        want="0",
    ),
    delete("memory", "memories", uid("ad00", 3), 204),
    delete("memory_again", "memories", uid("ad00", 3), 404),
    # The profile is being rebuilt; the deletion takes the claim back.
    Sql(
        "claimed",
        "INSERT INTO engine.human_profile_state (user_id, pending_facts, claimed_at) "
        f"VALUES ('{{user:{USER}}}', 3, '2026-12-01T10:00:00Z')",
    ),
    delete("fact", "facts", uid("ab00", 2), 204),
    delete("fact_again", "facts", uid("ab00", 2), 404),
    get("groups_after_the_fact", "groups", status=200),
    delete("group", "groups", uid("ac00", 1), 204),
    delete("group_again", "groups", uid("ac00", 1), 404),
    delete("group_of_one", "groups", uid("ac00", 2), 204),
    *(get(f"{rows}_left", rows, status=200) for rows in LISTS),
    Settle("deleted"),
    Calls("no_calls", {"": 0}),
    Sql(
        "due",
        f"SELECT rebuild_due FROM engine.human_profile_state WHERE user_id = '{{user:{USER}}}'",
        want="t",
    ),
    Sql(
        "tombstones",
        "SELECT string_agg(kind || ' ' || right(id::text, 1), ',' ORDER BY kind, id) "
        "FROM engine.row_deletions WHERE id::text LIKE '00000000-0000-4000-a%'",
        want="fact 1,fact 2,fact 3,fact 4,memory 3",
    ),
]
