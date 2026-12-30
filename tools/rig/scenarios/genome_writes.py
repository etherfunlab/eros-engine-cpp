# SPDX-License-Identifier: MIT
"""Genomes created and updated through the service routes, and every card and body they refuse."""

import json

from steps import JSON, SECRETS, Calls, Http, Settle, Sql

ZONE = "UTC"

HEADERS = {"x-genome-write-secret": SECRETS["GENOME_WRITE_SECRET"]}
CREATE = "/svc/v1/genomes"
GIVEN = "0ca4d000-0000-4000-8000-000000000001"
UNKNOWN = "0ca4d000-0000-4000-8000-000000000002"
LIMIT = 65536  # The most a card may be, in bytes, written without white space.


def card(name: object = "Rowan", prompt: object = "你是 Rowan。", top=None, **data) -> dict:
    """A card of version 1.1; `top` replaces its fields and `data` those of its data."""
    fields = {"name": name, "system_prompt": prompt} | data
    return {"spec": "eros-character", "spec_version": "1.1", "data": fields} | (top or {})


def sized(size: int) -> dict:
    empty = len(json.dumps(card("Large", ""), separators=(",", ":")))
    return card("Large", "a" * (size - empty))


def without(name: str) -> dict:
    whole = card()
    whole["data"].pop(name)
    return whole


CARDS = {
    "not_an_object": "card",
    "null": None,
    "empty": {},
    "spec_missing": {"spec_version": "1", "data": card()["data"]},
    "spec_other": card(top={"spec": "chara_card_v2"}),
    "version_missing": {"spec": "eros-character", "data": card()["data"]},
    "version_number": card(top={"spec_version": 1}),
    "version_unknown": card(top={"spec_version": "2"}),
    "top_unknown": card(top={"extra": 1}),
    "data_missing": {"spec": "eros-character", "spec_version": "1"},
    "data_not_an_object": card(top={"data": []}),
    "data_unknown": card(extra=1),
    "name_missing": without("name"),
    "name_blank": card(" \u3000\t"),
    "name_number": card(1),
    "prompt_missing": without("system_prompt"),
    "prompt_blank": card(prompt="\n"),
    "tip_number": card(tip_personality=1),
    "art_list": card(art_metadata=[]),
    "too_large": sized(LIMIT + 1),
    "nul_in_the_name": card("Ro\0wan"),
    "nul_in_a_nested_value": card(art_metadata={"look": [{"hair": "re\0d"}]}),
    "nul_in_a_nested_key": card(art_metadata={"look": {"ha\0ir": "red"}}),
    # The first fault is the one told.
    "several_faults": card("", tip_personality=1, top={"spec_version": "2", "extra": "\0"}),
}

BODIES = {
    "no_body": "",
    "not_json": "card",
    "cut": '{"card":{"spec":"eros-character"',
    "list": "[]",
    "no_fields": "{}",
    "unknown_field": {"card": card(), "name": "Rowan"},
    "duplicate_card": '{"card":{},"card":{}}',
    "trailing": '{"card":{}} x',
}


def write(name: str, method: str, path: str, body, status: int, **options) -> Http:
    return Http(name, method, path, body, headers=HEADERS, status=status, **options)


def stored(name: str, genome: str, want: str) -> Sql:
    columns = "name, system_prompt, coalesce(tip_personality, '-'), art_metadata"
    query = f"SELECT concat_ws('|', {columns}) FROM engine.persona_genomes WHERE id = '{genome}'"
    return Sql(name, query, want=want)


FULL = card(
    tip_personality="shy",
    art_metadata={"z": 1.5, "a": [None, True, "红"], "n": 1e20, "empty": {}},
)
FULL_ROW = (
    'Rowan|你是 Rowan。|shy|{"a": [null, true, "红"], "n": 100000000000000000000, "z": 1.5, '
    '"empty": {}}'
)

STEPS = [
    write("create", "POST", CREATE, {"card": FULL}, 201, save={"genome": "id"}),
    stored("created", "{genome}", FULL_ROW),
    write("create_with_id", "POST", CREATE, {"id": GIVEN, "card": card("Sorrel")}, 201),
    # The id is taken: the answer is its own, and the card is not written.
    write("create_again", "POST", CREATE, {"id": GIVEN, "card": card("Other")}, 200),
    stored("not_written", GIVEN, "Sorrel|你是 Rowan。|-|{}"),
    write("create_null_id", "POST", CREATE, {"id": None, "card": card("Teasel")}, 201),
    write("create_as_large_as_allowed", "POST", CREATE, {"card": sized(LIMIT)}, 201),
    write("update", "PUT", f"{CREATE}/{GIVEN}", {"card": card("Tansy", art_metadata=None)}, 204),
    stored("updated", GIVEN, "Tansy|你是 Rowan。|-|{}"),
    write("update_unknown", "PUT", f"{CREATE}/{UNKNOWN}", {"card": card()}, 404),
    write("update_bad_id", "PUT", f"{CREATE}/abc", {"card": card()}, 400),
    write("update_bad_id_and_body", "PUT", f"{CREATE}/abc", "{", 400),
    write("update_with_id", "PUT", f"{CREATE}/{GIVEN}", {"id": GIVEN, "card": card()}, 400),
    write("create_bad_id", "POST", CREATE, {"id": "abc", "card": card()}, 400),
    *(
        step
        for name, body in (BODIES | {f"card_{k}": {"card": v} for k, v in CARDS.items()}).items()
        for step in (
            write(f"create_{name}", "POST", CREATE, body, 400),
            write(f"update_{name}", "PUT", f"{CREATE}/{GIVEN}", body, 400),
        )
    ),
    *(
        write(
            f"create_type_{name}", "POST", CREATE, {"card": card("Typed")}, status, content_type=t
        )
        for name, t, status in (
            ("missing", None, 400),
            ("text", "text/plain", 400),
            ("with_charset", f"{JSON}; charset=utf-8", 201),
        )
    ),
    # Whoever is not admitted is not told what is wrong with the body.
    Http("create_not_admitted", "POST", CREATE, "{", status=403),
    stored("unchanged", GIVEN, "Tansy|你是 Rowan。|-|{}"),
    Settle("written"),
    Calls("no_calls", {"": 0}),
]
