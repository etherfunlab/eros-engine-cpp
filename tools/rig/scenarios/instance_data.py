# SPDX-License-Identifier: MIT
"""What the v2 routes serve of one persona instance: both sides of the relationship's insight, and
the persona's items, of a genome's instance and of a BYOC one."""

from steps import Calls, Http, Settle, Sql

ZONE = "UTC"
USER, OTHER = "instance_data", "instance_data_other"


def uid(kind: str, number: int) -> str:
    """A fixed id: `kind` is four hex digits."""
    return f"00000000-0000-4000-{kind}-{number:012d}"


NOBODY = uid("bfff", 0)
GENOME, PLAIN_GENOME = uid("ba00", 1), uid("ba00", 2)
# The instance with presets and rows, one of a genome without presets, a BYOC one, an archived one.
FULL, PLAIN, BYOC, ARCHIVED = (uid("bb00", number) for number in range(1, 5))
SESSION, MESSAGE = uid("bd00", 1), uid("bd00", 2)

SEED = f"""
INSERT INTO engine.persona_genomes (id, name, system_prompt, art_metadata) VALUES
  ('{GENOME}', 'rig items', 'p', '{{"wardrobe": ["白色开衫", "scarf", "", 5, null, "scarf"],
    "possessions": ["a \\"lamp\\"", "  ring  ", "scarf"]}}'),
  ('{PLAIN_GENOME}', 'rig no items', 'p', '{{"wardrobe": "scarf"}}');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid, status, byoc_key) VALUES
  ('{FULL}', '{GENOME}', '{{user:{USER}}}', 'active', NULL),
  ('{PLAIN}', '{PLAIN_GENOME}', '{{user:{USER}}}', 'active', NULL),
  ('{BYOC}', NULL, '{{user:{USER}}}', 'active', decode(repeat('ba', 32), 'hex')),
  ('{ARCHIVED}', NULL, '{{user:{USER}}}', 'archived', decode(repeat('bb', 32), 'hex'));
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel)
VALUES ('{SESSION}', '{{user:{USER}}}', '{FULL}', 'text');
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at)
VALUES ('{MESSAGE}', '{SESSION}', 'user', 'for you', '2026-12-01T10:00:00Z');
INSERT INTO engine.persona_instance_items
  (id, instance_id, kind, name, source, user_message_id, created_at) VALUES
  ('{uid("bc00", 1)}', '{FULL}', 'item', 'ring', 'gift', '{MESSAGE}',
   '2026-12-01T10:00:00Z'),
  ('{uid("bc00", 2)}', '{FULL}', 'clothing', 'scarf', 'caller', NULL, '2026-12-01T10:00:01.5Z'),
  ('{uid("bc00", 3)}', '{FULL}', 'item', 'bell', 'caller', NULL, '2026-12-01T10:00:01.5Z'),
  ('{uid("bc00", 4)}', '{BYOC}', 'item', '摩托车', 'gift', NULL, '2026-12-01T10:00:00Z');
"""

INSIGHTS = "".join(
    f"INSERT INTO engine.{table} (instance_id, location, occupation, current_situation, desires, "
    "vulnerabilities, habits, personal_values, likes, dislikes, relationships, updated_at) VALUES "
    f"('{FULL}', '{place}', 'baker', '', 'a \"rest\"', NULL, 'tea', '真诚', "
    "ARRAY['rain', '茶'], ARRAY[]::text[], ARRAY['a sister'], '2026-12-01T10:00:00.120Z');\n"
    for table, place in (("character_insights", "Oslo"), ("user_insights", "東京"))
)


def items(instance: str, item: str | None = None) -> str:
    return f"/v2/comp/instance/{instance}/items" + (f"/{item}" if item else "")


def add(name: str, body: object, status: int, instance: str = FULL, **options) -> Http:
    return Http(name, "POST", items(instance), body, status=status, **{"user": USER} | options)


def named(name: object) -> dict:
    return {"kind": "item", "name": name}


# An item's body, and the status it gets from an instance of the caller's own.
BODIES = {
    "empty": (400, ""),
    "cut": (400, '{"kind":"item"'),
    "no_fields": (422, "{}"),
    "no_name": (422, '{"kind":"item"}'),
    "no_kind": (422, '{"name":"x"}'),
    "null_name": (422, named(None)),
    "number": (422, named(5)),
    "kind_unknown": (422, '{"kind":"pet","name":"x"}'),
    "kind_upper_case": (422, '{"kind":"Item","name":"x"}'),
    "kind_null": (400, '{"kind":null,"name":"x"}'),
    "kind_object": (422, '{"kind":{"item":5},"name":"x"}'),
    "twice": (422, '{"kind":"item","kind":"item","name":"x"}'),
    "short_array": (422, '["item"]'),
    "a_string": (422, '"item"'),
    "trailing": (400, '{"kind":"item","name":"x"} x'),
    "blank": (422, named(" \t ")),
    "blank_wide": (422, named("\u3000")),
    "too_long": (422, named("字" * 65)),
    "line_break": (422, named("a\nb")),
    "line_separator": (422, named("a\u2028b")),
    "control": (422, named("a\u0085b")),
}
GOOD = {
    "trimmed": {"kind": "clothing", "name": " \n帽子\u3000"},
    "longest": named("字" * 64),
    "same_name": named("ring"),
    "unknown_field": {"kind": "item", "name": "x", "source": "gift"},
    "array": ["item", "in order"],
    "kind_as_object": {"kind": {"item": None}, "name": "y"},
}

ITEMS = [
    *(
        Http(f"items_{name}", "GET", items(instance), user=USER, status=status)
        for name, instance, status in (
            ("full", FULL, 200),
            ("plain", PLAIN, 200),
            ("byoc", BYOC, 200),
            ("archived", ARCHIVED, 404),
            ("unknown", NOBODY, 404),
        )
    ),
    # What is wrong with the body is told before what is wrong with the instance, and that before
    # what is wrong with the name.
    *(add(f"refused_{name}", body, status) for name, (status, body) in BODIES.items()),
    *(
        Http(f"unknown_{name}", "POST", items(NOBODY), body, user=USER)
        for name, (_, body) in BODIES.items()
    ),
    add("blank_of_another", named(" "), 403, user=OTHER),
    add("no_type", named("x"), 415, content_type="text/plain"),
    *(add(f"add_{name}", body, 201) for name, body in GOOD.items()),
    add("add_byoc", named("bell"), 201, BYOC, save={"item": "id"}),
    add("add_archived", named("x"), 404, ARCHIVED),
    add("add_another", named("x"), 403, user=OTHER),
    add("add_nobody", named("x"), 401, user=None),
    *(
        Http(f"delete_{name}", "DELETE", items(instance, item), user=user, status=status)
        for name, instance, item, user, status in (
            ("another", FULL, uid("bc00", 1), OTHER, 403),
            ("nobody", FULL, uid("bc00", 1), None, 401),
            ("unknown", FULL, NOBODY, USER, 404),
            ("of_another_instance", FULL, uid("bc00", 4), USER, 404),
            ("archived", ARCHIVED, uid("bc00", 1), USER, 404),
            ("no_instance", NOBODY, uid("bc00", 1), USER, 404),
            ("gift", FULL, uid("bc00", 1), USER, 204),
            ("gift_again", FULL, uid("bc00", 1), USER, 404),
            ("byoc", BYOC, "{item}", USER, 204),
            ("byoc_again", BYOC, "{item}", USER, 404),
        )
    ),
    Http("items_full_left", "GET", items(FULL), user=USER, status=200),
    Http("items_byoc_left", "GET", items(BYOC), user=USER, status=200),
    Http("items_another", "GET", items(BYOC), user=OTHER, status=403),
    Http("items_nobody", "GET", items(BYOC), status=401),
]


def insight(name: str, instance: str, user: str | None = USER, status: int = 200) -> list[Http]:
    return [
        Http(
            f"{side}_{name}",
            "GET",
            f"/v2/comp/instance/{instance}/insight/{side}",
            user=user,
            status=status,
        )
        for side in ("character", "user")
    ]


STEPS = [
    Sql("seed", SEED),
    *insight("none", FULL),
    Sql("insights", INSIGHTS),
    *insight("full", FULL),
    *insight("byoc", BYOC),
    *insight("archived", ARCHIVED, status=404),
    *insight("unknown", NOBODY, status=404),
    *insight("another", FULL, OTHER, 403),
    *insight("nobody", FULL, None, 401),
    *ITEMS,
    Settle("done"),
    Calls("no_calls", {"": 0}),
    Sql(
        "items_stored",
        f"SELECT count(*) FROM engine.persona_instance_items WHERE instance_id = '{FULL}'",
        want=str(2 + len(GOOD)),
    ),
]
