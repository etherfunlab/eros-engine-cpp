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
        Http(
            f"path_image_request_{name}",
            "GET",
            f"/comp/chat/{first}/messages/{second}/image-request",
            user=USER,
        )
        for name, (first, second) in PAIRS.items()
    ),
    Http("wrong_method", "PUT", "/comp/chat/{session}/history", user=USER),
    Http("nobody", "GET", "/comp/chat/x/history?limit=x"),
    Settle("refused"),
    Calls("no_calls", {"": 0}),
]
