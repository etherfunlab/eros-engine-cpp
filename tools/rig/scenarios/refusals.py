# SPDX-License-Identifier: MIT
"""Requests that no handler gets: without a good token, with a method the route does not have, or
to a path nobody serves. Which of these a server looks at first is the other server's to say.
"""

import tokens
from steps import Calls, Http, Settle, Sql

ZONE = "UTC"
USER = "refused"
NOBODY = "00000000-0000-4000-8000-000000000000"
START = "/comp/chat/start"
SEND = f"/comp/chat/{NOBODY}/message/stream"

GOOD = tokens.bearer(USER)
AUTHORIZATIONS = {
    "none": None,
    "empty": "",
    "no_token": "Bearer",
    "blank_token": "Bearer ",
    "not_a_token": "Bearer nonsense",
    "no_signature": GOOD.rpartition(".")[0],
    "empty_signature": GOOD.rpartition(".")[0] + ".",
    "another_secret": tokens.bearer(USER, secret="another"),
    "expired": tokens.bearer(USER, seconds=-3600),
    "another_scheme": "Basic cmlnOnJpZw==",
    "lower_case_scheme": GOOD.replace("Bearer", "bearer"),
}


def requests(name: str, method: str, path: str, body: object = None) -> list[Http]:
    """The request with a good token and without any."""
    return [
        Http(f"{name}_as_user", method, path, body, user=USER),
        Http(f"{name}_as_nobody", method, path, body),
    ]


STEPS = [
    *(
        Http(f"{route}_token_{name}", "POST", path, "{", authorization=value)
        for route, path in (("start", START), ("send", SEND))
        for name, value in AUTHORIZATIONS.items()
    ),
    *(
        step
        for route, path in (("start", START), ("send", SEND))
        for method in ("GET", "HEAD", "PUT", "DELETE", "OPTIONS")
        for step in requests(f"{route}_{method.lower()}", method, path)
    ),
    *(
        step
        # Not HEAD, whose content-length would differ by the length of the server's name.
        for method in ("POST", "PUT", "DELETE", "OPTIONS")
        for step in requests(f"health_{method.lower()}", method, "/healthz")
    ),
    *requests("root", "GET", "/"),
    *requests("unknown", "GET", "/nowhere"),
    *requests("unknown_post", "POST", "/nowhere", "{"),
    *requests("unknown_beside_a_route", "POST", "/comp/chat", "{"),
    *requests("unknown_below_a_route", "POST", f"{START}/x", "{"),
    *requests("slash_after_a_route", "POST", f"{START}/", "{"),
    *requests("slash_after_health", "GET", "/healthz/"),
    *requests("upper_case_route", "POST", "/comp/chat/Start", "{"),
    Settle("refused"),
    Calls("no_calls", {"": 0}),
    Sql(
        "no_sessions",
        "SELECT count(*) FROM engine.chat_sessions WHERE user_id = '{user:refused}'",
        want="0",
    ),
]
