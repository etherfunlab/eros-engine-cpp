# SPDX-License-Identifier: MIT
"""Managing a group: made, listed, renamed, joined, left and dissolved, and every refusal of those
routes. No group turn is sent.
"""

import json

from steps import Calls, Http, Settle, Sql

ZONE = "UTC"

OWNER, OTHER = "group_owner", "group_other"
CREATE, LIST = "/v2/comp/group", "/v2/comp/groups"
GROUP = "/v2/comp/group/{group}"
MEMBERS = f"{GROUP}/members"


def uid(kind: str, number: int) -> str:
    """A fixed id: `kind` is four hex digits."""
    return f"00000000-0000-4000-{kind}-{number:012d}"


def session(number: int) -> str:
    return uid("8920", number)


NOBODY = uid("89ff", 1)
# The text sessions of the owner, one persona each, and the odd ones.
SESSIONS = range(1, 10)
SECOND_OF_1, BYOC, WITHOUT_INSTANCE, VOICE, ARCHIVED, FOREIGN = range(11, 17)

GENOMES = ", ".join(f"('{uid('8900', n)}', 'Rig member {n}', 'p')" for n in (*SESSIONS, FOREIGN))
INSTANCES = ", ".join(
    f"('{uid('8910', n)}', '{uid('8900', n)}', '{{user:{OTHER if n == FOREIGN else OWNER}}}')"
    for n in (*SESSIONS, FOREIGN)
)


def seeded_session(number: int, instance: int | None, channel="text", archived="false") -> str:
    user = OTHER if number == FOREIGN else OWNER
    of = "NULL" if instance is None else f"'{uid('8910', instance)}'"
    return (
        f"('{session(number)}', '{{user:{user}}}', {of}, '{channel}', {archived}, "
        "'2026-12-01T10:00:00Z', '2026-12-01T10:00:00Z')"
    )


SESSION_ROWS = ", ".join(
    [
        *(seeded_session(n, n) for n in (*SESSIONS, FOREIGN)),
        seeded_session(SECOND_OF_1, 1),
        seeded_session(BYOC, BYOC),
        seeded_session(WITHOUT_INSTANCE, None),
        seeded_session(VOICE, 9, channel="voice"),
        seeded_session(ARCHIVED, 9, archived="true"),
    ]
)
SEED = f"""
INSERT INTO engine.persona_genomes (id, name, system_prompt) VALUES {GENOMES};
INSERT INTO engine.persona_instances (id, genome_id, owner_uid) VALUES {INSTANCES};
INSERT INTO engine.persona_instances (id, byoc_key, owner_uid)
VALUES ('{uid("8910", BYOC)}', decode(repeat('ab', 32), 'hex'), '{{user:{OWNER}}}');
INSERT INTO engine.chat_sessions
  (id, user_id, instance_id, channel, archived, created_at, last_active_at)
VALUES {SESSION_ROWS};
"""

# The newest visible row of a group, by turns: each row is a second later than the one before.
ROWS = {
    "a_user_row": ("user", "' 早  上 '", "NULL", "NULL"),
    "a_long_reply": ("assistant", "repeat('字🙂', 90)", "NULL", f"'{session(2)}'"),
    "a_picture": ("assistant", "' '", "'{\"image\": {}}'", f"'{session(1)}'"),
    "a_blank_row": ("assistant", r"E' \n\t'", "NULL", f"'{session(1)}'"),
    "a_product_answer": ("assistant", "'q'", "NULL", "NULL"),
}


def row(number: int, name: str) -> Sql:
    role, content, metadata, speaker = ROWS[name]
    channel = "'product_qa'" if name == "a_product_answer" else "NULL"
    return Sql(
        f"seed_{name}",
        "INSERT INTO engine.chat_messages "
        "(id, session_id, role, content, metadata, speaker_session_id, channel, sent_at) VALUES "
        f"('{uid('8930', number)}', '{{group}}', '{role}', {content}, {metadata}, {speaker}, "
        f"{channel}, '2026-12-01T10:00:{number:02d}Z')",
    )


def create(name: str, members, status: int = 200, user=OWNER, save=None, **body) -> Http:
    return Http(
        name,
        "POST",
        CREATE,
        body | {"member_session_ids": [session(n) for n in members]},
        user=user,
        status=status,
        save={save: "group_id"} if save else {},
    )


def add(name: str, member: str, status: int, user=OWNER, path: str = MEMBERS) -> Http:
    return Http(name, "POST", path, {"member_session_id": member}, user=user, status=status)


def rename(name: str, title, status: int, path: str = GROUP, user=OWNER) -> Http:
    return Http(name, "PATCH", path, {"title": title}, user=user, status=status)


def get(name: str, path: str = GROUP, status: int = 200, user=OWNER) -> Http:
    return Http(name, "GET", path, user=user, status=status)


def delete(name: str, path: str = GROUP, status: int = 204, user=OWNER) -> Http:
    return Http(name, "DELETE", path, user=user, status=status)


def members(name: str, group: str, want: str) -> Sql:
    """The members of a group in the order they joined, each by its number."""
    return Sql(
        name,
        "SELECT coalesce(string_agg(right(member_session_id::text, 2)::int::text, ',' "
        "ORDER BY joined_at, member_session_id), '') FROM engine.chat_session_members "
        f"WHERE group_session_id = '{group}'",
        want=want,
    )


# A session that cannot join a group whose member is the first one.
UNFIT = {
    "unknown": (404, NOBODY),
    "foreign": (404, session(FOREIGN)),
    "without_instance": (404, session(WITHOUT_INSTANCE)),
    "voice": (409, session(VOICE)),
    "archived": (409, session(ARCHIVED)),
    "byoc": (400, session(BYOC)),
    "a_member": (409, session(1)),
    "of_a_member": (409, session(SECOND_OF_1)),
}

TITLES = {
    "longest": (200, "字" * 64),
    "too_long": (422, "字" * 65),
    "longest_after_trimming": (200, " " + "🙂" * 64 + "　"),
    "empty": (422, ""),
    "blank": (422, "　 "),
    "control": (422, "a\u0007b"),
    "newline_within": (422, "a\nb"),
    "newline_at_the_end": (200, "a\n"),
    "c1_control": (422, "a\u0085b"),
    "zero_width_space": (200, "\u200b"),
    "null": (200, None),
}

LIST_OF_ONE = json.dumps([session(1)])
CREATE_BODIES = {
    "missing": (400, ""),
    "not_json": (400, "{"),
    "no_members": (422, "{}"),
    "null_members": (422, '{"member_session_ids":null}'),
    "members_a_string": (422, f'{{"member_session_ids":"{session(1)}"}}'),
    "member_not_a_uuid": (422, '{"member_session_ids":["x"]}'),
    "member_a_number": (422, '{"member_session_ids":[1]}'),
    "title_a_number": (422, f'{{"title":1,"member_session_ids":{LIST_OF_ONE}}}'),
    "twice": (422, f'{{"member_session_ids":{LIST_OF_ONE},"member_session_ids":[]}}'),
    "short_array": (422, '["t"]'),
    "long_array": (400, f'["t",{LIST_OF_ONE},1]'),
    # The members are looked at before the title.
    "empty_members": (422, '{"title":"","member_session_ids":[]}'),
    # The title before the sessions.
    "bad_title": (422, f'{{"title":"","member_session_ids":["{NOBODY}"]}}'),
}
RENAME_BODIES = {
    "missing": (400, ""),
    "number": (422, '{"title":1}'),
    "short_array": (422, "[]"),
    "in_order": (200, '["in order"]'),
    "unknown_field": (200, '{"title":"b","more":[1]}'),
    "no_title": (200, "{}"),
}
ADD_BODIES = {
    "missing": (400, ""),
    "no_member": (422, "{}"),
    "null_member": (422, '{"member_session_id":null}'),
    "not_a_uuid": (422, '{"member_session_id":"x"}'),
}


def bodies(route: str, method: str, path: str, cases: dict) -> list[Http]:
    return [
        Http(f"{route}_body_{name}", method, path, body, user=OWNER, status=status)
        for name, (status, body) in cases.items()
    ]


NOWHERE = f"/v2/comp/group/{NOBODY}"


def not_found(prefix: str, path: str, user=OWNER) -> list[Http]:
    """Every route of one group that is not there for `user`."""
    return [
        get(f"{prefix}_get", path, 404, user),
        rename(f"{prefix}_rename", "x", 404, path, user),
        add(f"{prefix}_add", session(4), 404, user, f"{path}/members"),
        delete(f"{prefix}_remove", f"{path}/members/{session(1)}", 404, user),
        delete(f"{prefix}_archive", path, 404, user),
    ]


STEPS = [
    Sql("seed", SEED),
    get("list_none", LIST),
    create("create", (2, 1), save="group", title="  周末 \"爬山\" "),
    members("in_the_order_given", "{group}", "2,1"),
    get("get"),
    *(
        step
        for number, name in enumerate(ROWS, start=1)
        for step in (row(number, name), get(f"get_after_{name}"))
    ),
    Http("read", "POST", "/comp/chat/{group}/read", user=OWNER, status=200),
    get("get_after_read"),
    *(rename(f"title_{name}", title, status) for name, (status, title) in TITLES.items()),
    *bodies("rename", "PATCH", GROUP, RENAME_BODIES),
    rename("title_kept", "kept", 200),
    # Members come and go.
    add("add", session(3), 200),
    delete("remove", f"{MEMBERS}/{session(2)}"),
    delete("remove_again", f"{MEMBERS}/{session(2)}", 404),
    delete("remove_never_in", f"{MEMBERS}/{NOBODY}", 404),
    add("add_back", session(2), 200),
    members("the_one_that_left_is_last", "{group}", "1,3,2"),
    *(add(f"add_{name}", member, status) for name, (status, member) in UNFIT.items()),
    add("add_a_group", "{group}", 409),
    *bodies("add", "POST", MEMBERS, ADD_BODIES),
    # A creation that is refused leaves nothing.
    *(
        Http(
            f"create_with_{name}",
            "POST",
            CREATE,
            {"member_session_ids": [session(1), member]},
            user=OWNER,
            status=status,
        )
        for name, (status, member) in UNFIT.items()
    ),
    *bodies("create", "POST", CREATE, CREATE_BODIES),
    create("create_eight", range(1, 9), 409),
    Sql(
        "one_group",
        "SELECT count(*) FROM engine.chat_sessions "
        f"WHERE channel = 'group' AND user_id = '{{user:{OWNER}}}'",
        want="1",
    ),
    # Seven seats.
    create("create_seven", range(1, 8), save="full"),
    add("add_the_eighth", session(8), 409, path="/v2/comp/group/{full}/members"),
    add("add_one_twice", session(SECOND_OF_1), 409, path="/v2/comp/group/{full}/members"),
    Sql(
        "archive_a_member",
        f"UPDATE engine.chat_sessions SET archived = true WHERE id = '{session(5)}'",
    ),
    get("get_without_the_archived", "/v2/comp/group/{full}"),
    add("add_in_its_place", session(8), 200, path="/v2/comp/group/{full}/members"),
    members("the_archived_keeps_its_row", "{full}", "1,2,3,4,5,6,7,8"),
    Sql(
        "the_older_is_active",
        "UPDATE engine.chat_sessions SET last_active_at = '2100-12-01T10:00:00Z' "
        "WHERE id = '{group}'",
    ),
    get("list_two", LIST),
    # Not the caller's, not there, not a group, not an id.
    get("other_list", LIST, user=OTHER),
    *not_found("other", GROUP, OTHER),
    *not_found("nowhere", NOWHERE),
    *not_found("one_to_one", f"/v2/comp/group/{session(1)}"),
    Http("bad_id", "GET", "/v2/comp/group/x", user=OWNER, status=400),
    Http("bad_id_and_body", "PATCH", "/v2/comp/group/x", "{", user=OWNER, status=400),
    Http("bad_member_id", "DELETE", f"{MEMBERS}/x", user=OWNER, status=400),
    Http("bad_title_nowhere", "PATCH", NOWHERE, {"title": ""}, user=OWNER, status=422),
    Http("no_content_type", "POST", CREATE, "{}", user=OWNER, content_type=None, status=415),
    Http("nobody", "GET", LIST, status=401),
    Http("wrong_method", "PUT", GROUP, user=OWNER, status=405),
    Http("wrong_method_of_a_member", "GET", f"{MEMBERS}/{session(1)}", user=OWNER, status=405),
    # Dissolved.
    delete("archive"),
    *not_found("archived", GROUP),
    get("list_one", LIST),
    members("a_dissolved_group_keeps_its_members", "{group}", "1,3,2"),
    Settle("done"),
    Calls("no_calls", {"": 0}),
]
