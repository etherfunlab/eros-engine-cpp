# SPDX-License-Identifier: MIT
"""Paths and query strings the routes that read a session refuse, or read in a way of their own.

Which answer is right is the other server's to say. The session exists, so an answer of 200 shows
what the query was taken for.
"""

from steps import Calls, Http, Settle, Sql

ZONE = "UTC"
USER = "queries"
SOME = "00000000-0000-4000-8000-000000000000"

# Query strings both histories take.
QUERIES = {
    "empty": "",
    "separators": "&&",
    "no_value": "limit",
    "empty_value": "limit=",
    "word": "limit=x",
    "float": "limit=1.0",
    "plus": "limit=+1",
    "plus_escaped": "limit=%2B1",
    "minus": "limit=-",
    "space": "limit=%201",
    "underscore": "limit=1_0",
    "leading_zeros": "limit=0002",
    "biggest": "limit=9223372036854775807",
    "too_big": "limit=9223372036854775808",
    "smallest": "limit=-9223372036854775808",
    "too_small": "limit=-9223372036854775809",
    "offset_empty": "offset=",
    "offset_word": "offset=x",
    "offset_biggest": "offset=9223372036854775807",
    "both_bad": "offset=x&limit=y",
    "twice": "limit=1&limit=2",
    "twice_first_bad": "limit=x&limit=2",
    "twice_second_bad": "limit=1&limit=x",
    "twice_unknown": "x=1&x=2",
    "unknown": "colour=blue",
    "unknown_no_name": "=1",
    "key_escaped": "%6cimit=x",
    "key_upper_case": "LIMIT=x",
    "key_not_utf8": "%ff=1",
    "value_not_utf8": "limit=%ff",
    "value_not_ascii": "limit=%E4%BD%A0",
    "value_a_quote": "limit=%22",
    "value_a_break": "limit=%0A",
    "bad_escape": "limit=%zz",
    "cut_escape": "limit=%2",
    "semicolon": "limit=1;offset=x",
    "second_equals": "limit=1=2",
    "null": "limit=null",
}

# Query strings only the slim history gives a meaning.
CURSORS = {
    "empty": "before=",
    "no_value": "after",
    "word": "around=x",
    "cut": "before=00000000-0000-4000-8000-00000000000",
    "bad_character": "before=00000000-0000-4000-8000-00000000000g",
    "bare": f"before={SOME.replace('-', '')}",
    "braces": f"before=%7B{SOME}%7D",
    "urn": f"before=urn:uuid:{SOME}",
    "upper_case": "before=00000000-0000-4000-8000-00000000000A",
    "space": f"before=%20{SOME}",
    "twice": f"before={SOME}&before={SOME}",
    "two": f"before={SOME}&after={SOME}",
    "two_bad": "before=x&after=y",
    "two_second_bad": f"before={SOME}&after=y",
    "bad_limit_too": "limit=x&before=x",
}

# Query strings of the affinity event route. Without an `after` nothing is waited for.
WAITS = {
    "wait_empty": "wait=",
    "wait_word": "wait=x",
    "wait_negative": "wait=-1",
    "wait_minus_zero": "wait=-0",
    "wait_plus_escaped": "wait=%2B1",
    "wait_float": "wait=0.5",
    "wait_biggest": "wait=18446744073709551615",
    "wait_too_big": "wait=18446744073709551616",
    "wait_twice": "wait=1&wait=2",
    "after_empty": "after=&wait=0",
    "after_word": "after=x",
    "after_bare": f"after={SOME.replace('-', '')}&wait=0",
    "both_bad": "wait=x&after=x",
}

# Query strings of a user's own rows.
POSITIONS = {
    "at_empty": "before=",
    "at_word": "before=x",
    "at_a_date": "before=2026-12-01",
    "at_no_offset": "before=2026-12-01T10:00:00",
    "at_impossible": "before=2026-13-01T10:00:00Z",
    "at_too_long": "before=2026-12-01T10:00:00ZZ",
    "at_relaxed": f"before=2026-12-1T1:2:3Z&before_id={SOME}",
    "at_spaces": f"before=%202026-12-01T10:00:00Z&before_id={SOME}",
    "at_plus": f"before=2026-12-01T10:00:00+00:00&before_id={SOME}",
    "at_nanoseconds": f"before=2026-12-01T10:00:00.123456789Z&before_id={SOME}",
    "at_leap_second": f"before=2016-12-31T23:59:60Z&before_id={SOME}",
    "at_year_zero": f"before=0000-01-01T00:00:00Z&before_id={SOME}",
    "id_empty": "before_id=",
    "id_bad_first": "before_id=x&before=x&limit=x",
}

# One segment that is no id.
SEGMENTS = {
    "word": "abc",
    "bad_character": "00000000-0000-4000-8000-00000000000g",
    "bad_groups": "00000000-0000-4000-8000000000000000",
    "too_long": SOME + "0",
    "escaped": "%61%20b",
    "escaped_slash": "a%2Fb",
    "not_utf8": "%ff",
    "not_ascii": "%E4%BD%A0",
    "quote": "%22",
}

# The routes with one id, as the text before it and after it.
ROUTES = {
    "history": ("GET", "/comp/chat/", "/history"),
    "slim": ("GET", "/bff/v1/comp/chat/", "/history"),
    "sessions": ("GET", "/comp/chat/", "/sessions"),
    "profile": ("GET", "/comp/user/", "/profile"),
    "character": ("GET", "/comp/instance/", "/profile"),
    "read": ("POST", "/comp/chat/", "/read"),
    "archive": ("DELETE", "/comp/instance/", "/sessions"),
    "affinity": ("GET", "/bff/v1/comp/affinity/", ""),
    "affinity_event": ("GET", "/bff/v1/comp/affinity/", "/event"),
    "affinities": ("GET", "/bff/v1/comp/affinities/", ""),
    "facts": ("GET", "/v2/comp/user/", "/facts"),
    "fact_groups": ("GET", "/v2/comp/user/", "/fact-groups"),
    "memories": ("GET", "/v2/comp/user/", "/memories"),
    "insight_character": ("GET", "/v2/comp/instance/", "/insight/character"),
    "insight_user": ("GET", "/v2/comp/instance/", "/insight/user"),
    "items": ("GET", "/v2/comp/instance/", "/items"),
    "item_add": ("POST", "/v2/comp/instance/", "/items"),
}

# The routes with two, as the text before each and after the second.
PAIR_ROUTES = {
    "image_request": ("GET", "/comp/chat/", "/messages/", "/image-request"),
    "fact_delete": ("DELETE", "/v2/comp/user/", "/facts/", ""),
    "fact_group_delete": ("DELETE", "/v2/comp/user/", "/fact-groups/", ""),
    "memory_delete": ("DELETE", "/v2/comp/user/", "/memories/", ""),
    "item_delete": ("DELETE", "/v2/comp/instance/", "/items/", ""),
}

PAIRS = {
    "first": ("x", SOME),
    "second": (SOME, "y"),
    "both": ("x", "y"),
    "first_not_utf8": ("%ff", "y"),
    "second_not_utf8": ("x", "%ff"),
    "both_not_utf8": ("%ff", "%fe"),
    "neither": (SOME, SOME),
}


def queries(route: str, path: str, table: dict[str, str]) -> list[Http]:
    return [
        Http(f"{route}_{name}", "GET", f"{path}?{query}", user=USER)
        for name, query in table.items()
    ]


STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    Http(
        "start",
        "POST",
        "/comp/chat/start",
        {"genome_id": "{genome}"},
        user=USER,
        save={"session": "session_id"},
        status=200,
    ),
    Sql(
        "rows",
        "INSERT INTO engine.chat_messages (session_id, role, content, sent_at) "
        "SELECT '{session}', 'user', 'row ' || n, "
        "'2026-12-01T10:00:00Z'::timestamptz + n * interval '1 second' "
        "FROM generate_series(1, 5) AS n",
    ),
    *queries("canonical", "/comp/chat/{session}/history", QUERIES),
    *queries("slim", "/bff/v1/comp/chat/{session}/history", QUERIES),
    *queries("cursor", "/bff/v1/comp/chat/{session}/history", CURSORS),
    *queries("affinity_event", "/bff/v1/comp/affinity/{session}/event", WAITS),
    *queries("affinities", "/bff/v1/comp/affinities/{user:queries}", QUERIES),
    *queries("facts", "/v2/comp/user/{user:queries}/facts", QUERIES | POSITIONS),
    *queries("fact_groups", "/v2/comp/user/{user:queries}/fact-groups", POSITIONS),
    *queries("memories", "/v2/comp/user/{user:queries}/memories", POSITIONS),
    *queries("unread_cursor", "/comp/chat/{session}/history", {"word": "before=x"}),
    # The path is looked at before the query.
    Http("path_before_query", "GET", "/comp/chat/x/history?limit=x", user=USER),
    # The query is looked at before the session.
    Http("query_before_session", "GET", f"/bff/v1/comp/chat/{SOME}/history?limit=x", user=USER),
    Http(
        "session_before_cursors",
        "GET",
        f"/bff/v1/comp/chat/{SOME}/history?before={SOME}&after={SOME}",
        user=USER,
    ),
    *(
        Http(f"path_{route}_{name}", method, before + segment + after, user=USER)
        for route, (method, before, after) in ROUTES.items()
        for name, segment in SEGMENTS.items()
    ),
    *(
        Http(f"path_{route}_{name}", method, before + first + between + second + after, user=USER)
        for route, (method, before, between, after) in PAIR_ROUTES.items()
        for name, (first, second) in PAIRS.items()
    ),
    Http("wrong_method", "PUT", "/comp/chat/{session}/history", user=USER),
    Http("nobody", "GET", "/comp/chat/x/history?limit=x"),
    Settle("refused"),
    Calls("no_calls", {"": 0}),
]
