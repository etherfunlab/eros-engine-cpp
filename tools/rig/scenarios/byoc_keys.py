# SPDX-License-Identifier: MIT
"""BYOC keys: issued with a ticket, redeemed for an instance, and refused to anyone else."""

import base64

from steps import SECRETS, Calls, Http, Settle, Sql, Ticket

ZONE = "UTC"

INIT = "/v2/comp/byoc/init"
CREATE = "/v2/comp/byoc/create"
OWNER, OTHER = "byoc_owner", "byoc_other"
OWN = SECRETS["BYOC_CALLER_SECRET"]
SUPER = SECRETS["SUPER_SECRET"]
ISSUED = {"key": "{key}", "ticket": "{ticket}"}


def post(
    name: str, path: str, body, status: int, user: str | None = OWNER, secret=OWN, **options
) -> Http:
    headers = {"x-byoc-caller-secret": secret}
    return Http(name, "POST", path, body, user=user, headers=headers, status=status, **options)


def encoded(size: int) -> str:
    return base64.urlsafe_b64encode(bytes(size)).rstrip(b"=").decode()


def instances(name: str, user: str, want: str) -> Sql:
    query = "SELECT count(*) FROM engine.persona_instances WHERE owner_uid = '{user:%s}'" % user
    return Sql(name, query, want=want)


VALUES = {
    "empty": (400, ""),
    "not_base64": (400, "!!!"),
    "standard_alphabet": (400, "+/" + encoded(32)[2:]),
    "short": (400, encoded(31)),
    "long": (400, encoded(33)),
    "loose_last_bits": (400, encoded(32)[:-1] + "B"),
    "other_bytes": (403, encoded(32)),
}

BODIES = {
    "missing": (400, ""),
    "not_json": (400, "key"),
    "no_fields": (422, "{}"),
    "ticket_missing": (422, '{"key":"a"}'),
    "unknown_field": (422, '{"key":"a","card":1}'),
    "number": (422, '{"key":1,"ticket":"a"}'),
    "twice": (422, '{"key":"a","key":"b"}'),
    "in_order": (403, '["a","b"]'),
}

STEPS = [
    post("init", INIT, None, 200, save={"key": "key", "ticket": "ticket"}),
    Ticket("ticket", OWNER, OWN),
    instances("nothing_is_stored_yet", OWNER, "0"),
    post("create", CREATE, ISSUED, 200, save={"instance": "instance_id"}),
    Sql(
        "the_instance_holds_the_key",
        "SELECT concat_ws(' ', genome_id IS NULL, owner_uid = '{user:byoc_owner}', status, "
        "byoc_key = decode(translate('{key}', '-_', '+/') || '=', 'base64')) "
        "FROM engine.persona_instances WHERE id = '{instance}'",
        want="t t active t",
    ),
    # The same key again is the same instance, an archived one active again.
    Sql(
        "archive",
        "UPDATE engine.persona_instances SET status = 'archived' WHERE id = '{instance}'",
    ),
    post("create_again", CREATE, ISSUED, 200),
    post("create_padded", CREATE, {"key": "{key}=", "ticket": "{ticket}="}, 200),
    instances("one_instance", OWNER, "1"),
    # The ticket binds the user and the secret.
    post("create_by_another", CREATE, ISSUED, 403, user=OTHER),
    post("create_with_the_super_key", CREATE, ISSUED, 403, secret=SUPER),
    post(
        "init_by_the_super_key",
        INIT,
        None,
        200,
        user=OTHER,
        secret=SUPER,
        save={"other_key": "key", "other_ticket": "ticket"},
    ),
    Ticket("ticket_of_the_super_key", OTHER, SUPER, key="other_key", ticket="other_ticket"),
    post("create_mixed", CREATE, {"key": "{other_key}", "ticket": "{ticket}"}, 403),
    instances("none_for_another", OTHER, "0"),
    *(
        post(f"{field}_{name}", CREATE, ISSUED | {field: value}, status)
        for field in ISSUED
        for name, (status, value) in VALUES.items()
    ),
    # What is wrong with the body is told before what is wrong with the secret.
    *(
        post(f"body_{name}", CREATE, body, status, secret="x")
        for name, (status, body) in BODIES.items()
    ),
    post("body_type", CREATE, ISSUED, 415, secret="x", content_type="text/plain"),
    post("init_with_a_body", INIT, "{", 403, secret="x"),
    post("init_without_a_token", INIT, None, 401, user=None),
    post("create_without_a_token", CREATE, "{", 401, user=None),
    instances("still_one_instance", OWNER, "1"),
    Settle("redeemed"),
    Calls("no_calls", {"": 0}),
]
