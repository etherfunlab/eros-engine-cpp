# SPDX-License-Identifier: MIT
"""Requests to the two chat routes that are refused, in each way their bodies and paths allow.

None of them runs a turn. A body that decodes is still refused by what comes after: an empty
`content`, or a genome that does not exist. Which answer is right is the other server's to say;
the scenario itself only checks that no row and no provider call came of it.
"""

import itertools
import json

from steps import JSON, Calls, Http, Settle, Sql

ZONE = "UTC"
USER = "malformed"
NOBODY = "00000000-0000-4000-8000-000000000000"
LIMIT = 2 * 1024 * 1024  # axum's default for a body.

# Bodies that are wrong before any field is looked at, or whose text is unusual.
ANY_ROUTE = {
    "empty": "",
    "blank": " \n",
    "cut_object": "{",
    "cut_string": '{"content":"a',
    "cut_after_key": '{"content"',
    "cut_literal": "tru",
    "bad_literal": "nul1",
    "bare_word": "hello",
    "single_quotes": "{'content':'a'}",
    "trailing_comma": '{"content":"",}',
    "missing_comma": '{"content":"" "tier":"a"}',
    "missing_colon": '{"content" ""}',
    "key_not_a_string": '{1:"a"}',
    "trailing_characters": '{"content":""} x',
    "two_values": "{}{}",
    "second_line": '{\n  "content": "",\n  "tier": }',
    "control_character": '{"content":"a\nb"}',
    "bad_escape": '{"content":"\\x"}',
    "bad_unicode_escape": '{"content":"\\u12g4"}',
    "lone_surrogate": '{"content":"\\ud800"}',
    "bad_utf8": b'{"content":"\xff"}',
    "byte_order_mark": b"\xef\xbb\xbf{}",
    "leading_zero": '{"content":01}',
    "bare_minus": '{"content":-}',
    "number_out_of_range": '{"content":1e999}',
    "too_deep": '{"x":' + "[" * 200 + "]" * 200 + "}",
    "deep_enough": '{"x":' + "[" * 120 + "]" * 120 + "}",
    "null": "null",
    "a_string": '"content"',
    "a_number": "5",
    "a_float": "1.50",
    "a_bool": "true",
    "an_array": "[]",
    "an_array_too_short": '["a"]',
}

START = {
    "no_ids": "{}",
    "null_ids": '{"genome_id":null,"instance_id":null}',
    "duplicate_field": f'{{"genome_id":"{NOBODY}","genome_id":null}}',
    "unknown_field": '{"unknown":{"a":[1,2]}}',
    "genome_not_a_string": '{"genome_id":5}',
    "genome_an_object": '{"genome_id":{}}',
    "genome_empty": '{"genome_id":""}',
    "genome_not_a_uuid": '{"genome_id":"aria"}',
    "genome_bad_character": '{"genome_id":"00000000-0000-4000-8000-00000000000g"}',
    "genome_bad_groups": '{"genome_id":"00000000-0000-4000-8000000000000000"}',
    "genome_bad_group_length": '{"genome_id":"0000000-00000-4000-8000-000000000000"}',
    "genome_unknown": f'{{"genome_id":"{NOBODY}"}}',
    "genome_without_hyphens": f'{{"genome_id":"{NOBODY.replace("-", "")}"}}',
    "genome_in_braces": f'{{"genome_id":"{{{NOBODY}}}"}}',
    "genome_a_urn": f'{{"genome_id":"urn:uuid:{NOBODY}"}}',
    "instance_unknown": f'{{"instance_id":"{NOBODY}"}}',
    "is_demo_a_string": '{"is_demo":"yes"}',
    "force_new_a_number": '{"force_new":1}',
    "channel_a_number": '{"channel":3}',
    "channel_unknown": '{"channel":"fax"}',
    "channel_before_ids": '{"channel":"Text"}',
    "fields_in_order": f'[null,"{NOBODY}",null,null,null]',
    "fields_in_order_too_many": f'[null,"{NOBODY}",null,null,null,null]',
}

ID = "rig-malformed-0000000000001"  # A `client_msg_id` of 27 characters.


def send(**fields) -> str:
    """A send that decodes unless `fields` spoil it, with the empty content that refuses it."""
    return json.dumps({"content": "", "client_msg_id": ID, **fields}, ensure_ascii=False)


# Each field of the send body with a value of the wrong type or outside its set. All of them carry
# an empty `content`, so one that decodes after all is refused for that.
FIELDS = {
    "content_null": send(content=None),
    "content_a_number": send(content=1),
    "client_msg_id_null": send(client_msg_id=None),
    "client_msg_id_a_bool": send(client_msg_id=True),
    "unknown_field": send(unknown={"a": None}),
    "traits_an_object": send(prompt_traits={}),
    "traits_of_strings": send(prompt_traits=["a"]),
    "trait_without_text": send(prompt_traits=[{"tag": "a", "text": "b"}, {"tag": "a"}]),
    "trait_tag_a_number": send(prompt_traits=[{"tag": 1, "text": "b"}]),
    "trait_unknown_field": send(prompt_traits=[{"tag": "a", "text": "b", "x": 1}]),
    "audit_a_string": send(audit="a"),
    "audit_user_a_number": send(audit={"user": 1}),
    "audit_metadata_an_array": send(audit={"metadata": []}),
    "tier_a_number": send(tier=1),
    "memory_scope_unknown": send(memory_scope="everything"),
    "memory_scope_a_number": send(memory_scope=1),
    "memory_scope_an_object": send(memory_scope={"full": None}),
    "memory_scope_two_keys": send(memory_scope={"full": None, "none": None}),
    "affinity_scope_unknown": send(affinity_scope="everything"),
    "affinity_scope_unknown_axis": send(affinity_scope=["warmth", "wit"]),
    "affinity_scope_axes": send(affinity_scope=["warmth"]),
    "affinity_scope_a_number": send(affinity_scope=1),
    "image_url_a_number": send(image_url=1),
    "image_a_string": send(image="a"),
    "image_force_a_string": send(image={"force": "yes"}),
    "image_style_unknown": send(image={"style": "rig"}),
    "image_unknown_field": send(image={"mode": "auto"}),
    "reply_to_not_a_uuid": send(reply_to_message_id="x"),
    "reply_to_a_number": send(reply_to_message_id=1),
    "user_timezone_a_number": send(user_timezone=8),
    "user_country_an_array": send(user_country=["SG"]),
    "user_region_a_bool": send(user_region=False),
    "user_gender_anything": send(user_gender={"a": 1}),
    "action_a_string": send(action="kiss"),
    "action_without_type": send(action={}),
    "action_type_unknown": send(action={"type": "wave"}),
    "action_type_a_number": send(action={"type": 1}),
    "action_item_unknown": send(action={"type": "give", "item": "moon"}),
    "action_kind_unknown": send(action={"type": "gift", "kind": "moon"}),
    "action_quantity_negative": send(action={"type": "give", "quantity": -1}),
    "action_quantity_a_float": send(action={"type": "give", "quantity": 1.5}),
    "action_quantity_too_big": send(action={"type": "give", "quantity": 4294967296}),
    "action_amount_a_string": send(action={"type": "tip", "amount_usd": "5"}),
    "action_clothing_wrong": send(action={"type": "sex_together", "remain_clothing": "some"}),
    "action_active_unknown": send(action={"type": "sex_together", "active": "nobody"}),
    "action_duration_unknown": send(action={"type": "date", "duration": "forever"}),
    "action_accessory_unknown": send(action={"type": "ask_wear_accessory", "accessory": "x"}),
    "outfit_a_number": send(outfit=1),
    "byok_a_string": send(byok="a"),
    "byok_empty": send(byok={}),
    "byok_unknown_field": send(byok={"key": "a"}),
    "byok_without_model": send(byok={"providers": {}}),
    "byok_model_an_object": send(byok={"providers": {}, "model": {"a": "b"}}),
    "byok_model_a_number": send(byok={"providers": {}, "model": 1}),
    "byok_provider_without_key": send(byok={"providers": {"mine": {"chat": "a"}}, "model": "m"}),
    "byok_provider_unknown_field": send(
        byok={"providers": {"mine": {"chat": "a", "api_key": "b", "url": "c"}}, "model": "m"}
    ),
    "byok_header_a_number": send(
        byok={
            "providers": {"mine": {"chat": "a", "api_key": "b", "headers": {"x": 1}}},
            "model": "m",
        }
    ),
    "byok_retry_depth_negative": send(byok={"providers": {}, "model": "m", "retry_depth": -1}),
    "byok_rule_without_pattern": send(byok={"providers": {}, "model": "m", "output_regex": [{}]}),
    "byok_decodes": send(byok={"providers": {}, "model": ["m@mine"], "fallback": "n@mine"}),
    "character_a_number": send(character=1),
    "character_without_the_secret": send(character="card"),
}

TRAIT = {"tag": "a", "text": "b"}

# Bodies that decode and hold a value validation refuses, in the order it looks at them.
VALUES = {
    "content_empty": send(),
    "content_too_long": send(content="长" * 4097),
    "action_give_without_item": send(content="a", action={"type": "give"}),
    "action_tip_of_nothing": send(content="a", action={"type": "tip", "amount_usd": 0}),
    "action_fkk_on_a_kiss": send(content="a", action={"type": "kiss", "fkk": True}),
    "action_quantity_zero": send(
        content="a", action={"type": "give", "item": "alcohol", "quantity": 0}
    ),
    "outfit_too_long": send(content="a", outfit="o" * 65),
    "outfit_two_lines": send(content="a", outfit="o\u2028o"),
    "outfit_and_ask_wear": send(content="a", outfit="o", action={"type": "ask_wear"}),
    "id_empty": send(content="a", client_msg_id=""),
    "id_too_short": send(content="a", client_msg_id="i" * 25),
    "id_too_long": send(content="a", client_msg_id="i" * 37),
    "id_with_a_space": send(content="a", client_msg_id="i" * 26 + " i"),
    "id_not_ascii": send(content="a", client_msg_id="é" * 14),
    "id_with_a_control_character": send(content="a", client_msg_id="i" * 26 + "\x7f"),
    "tier_empty": send(content="a", tier=""),
    "tier_upper_case": send(content="a", tier="Gold"),
    "tier_too_long": send(content="a", tier="t" * 33),
    "image_url_relative": send(content="a", image_url="/a.png"),
    "image_url_without_host": send(content="a", image_url="https:///a.png"),
    "image_url_with_a_space": send(content="a", image_url="https://a.invalid/a b.png"),
    "image_url_too_long": send(content="a", image_url="https://a.invalid/" + "a" * 2048),
    "image_ratio": send(content="a", image={"aspect_ratio": "2:1"}),
    "image_force": send(content="a", image={"force": True}),
    "traits_too_many": send(content="a", prompt_traits=[TRAIT] * 9),
    "trait_tag_empty": send(content="a", prompt_traits=[{"tag": "", "text": "b"}]),
    "trait_tag_too_long": send(content="a", prompt_traits=[{"tag": "t" * 33, "text": "b"}]),
    "trait_tag_upper_case": send(content="a", prompt_traits=[TRAIT, {"tag": "A", "text": "b"}]),
    "trait_text_blank": send(content="a", prompt_traits=[{"tag": "a", "text": " \u3000"}]),
    "trait_text_too_long": send(content="a", prompt_traits=[{"tag": "a", "text": "b" * 2001}]),
    "trait_text_two_lines": send(content="a", prompt_traits=[{"tag": "a", "text": "b\nc"}]),
    "audit_user_too_long": send(content="a", audit={"user": "u" * 257}),
    "audit_session_too_long": send(content="a", audit={"session_id": "s" * 257}),
    "audit_too_many_keys": send(
        content="a", audit={"metadata": {f"k{index}": "v" for index in range(17)}}
    ),
    "audit_key_empty": send(content="a", audit={"metadata": {"": "v"}}),
    "audit_key_with_a_space": send(content="a", audit={"metadata": {"a b": "v"}}),
    "audit_value_a_number": send(content="a", audit={"metadata": {"b": 1, "a": 2}}),
    "audit_value_too_long": send(content="a", audit={"metadata": {"a": "v" * 513}}),
    "byok_without_the_secret": send(content="a", byok={"providers": {}, "model": "m@mine"}),
}

# A refused value of each field that validation looks at. Every two of them go into one body, and
# the answer says which is looked at first.
FAULTS = (
    ("no_content", {"content": ""}),
    ("long_content", {"content": "长" * 4097}),
    ("action", {"action": {"type": "tip", "amount_usd": 0}}),
    ("outfit", {"outfit": "o" * 65}),
    ("client_msg_id", {"client_msg_id": "i"}),
    ("tier", {"tier": "Gold"}),
    ("image_url", {"image_url": "/a.png"}),
    ("image", {"image": {"aspect_ratio": "2:1"}}),
    ("image_force", {"image": {"force": True}}),
    ("traits", {"prompt_traits": [{"tag": "", "text": "b"}]}),
    ("audit", {"audit": {"metadata": {"": "v"}}}),
    ("byok", {"byok": {"providers": {}, "model": "m@mine"}}),
    ("character", {"character": "card"}),
)
PAIRS = {
    f"{first}_and_{second}": send(**{"content": "a", **one, **other})
    for (first, one), (second, other) in itertools.combinations(FAULTS, 2)
    if one.keys() != other.keys()
}

SEND_SHAPES = {
    "no_fields": "{}",
    "without_id": '{"content":""}',
    "without_content": f'{{"client_msg_id":"{ID}"}}',
    "duplicate_content": '{"content":"a","content":"b"}',
    "error_before_missing_field": '{"content":"a","tier":5}',
    "fields_in_order": '["a","b",null,5]',
}

PATHS = {
    "path_a_word": "abc",
    "path_bad_character": "00000000-0000-4000-8000-00000000000g",
    "path_bad_groups": "00000000-0000-4000-8000000000000000",
    "path_bad_group_length": "0000000-00000-4000-8000-000000000000",
    "path_too_long": NOBODY + "0",
    "path_escaped": "%61%20b",
    "path_not_utf8": "%ff",
    "path_not_ascii": "%E4%BD%A0",
}

CONTENT_TYPES = {
    "type_missing": None,
    "type_empty": "",
    "type_text": "text/plain",
    "type_text_json": "text/json",
    "type_not_a_mime": "json",
    "type_form": "application/x-www-form-urlencoded",
    "type_with_charset": "application/json; charset=utf-8",
    "type_with_suffix": "application/problem+json",
    "type_upper_case": "APPLICATION/JSON",
}


def padded(size: int) -> str:
    """A send of exactly `size` bytes."""
    return send(content="x" * (size - len(send())))


def post(route: str, path: str, name: str, body: str | bytes, content_type=JSON) -> Http:
    return Http(f"{route}_{name}", "POST", path, body, user=USER, content_type=content_type)


def posts(route: str, path: str, bodies: dict[str, str | bytes]) -> list[Http]:
    return [post(route, path, name, body) for name, body in bodies.items()]


START_PATH = "/comp/chat/start"
SEND_PATH = "/comp/chat/{session}/message/stream"

STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    Http(
        "session",
        "POST",
        START_PATH,
        {"genome_id": "{genome}"},
        user=USER,
        save={"session": "session_id"},
    ),
    *posts("start", START_PATH, ANY_ROUTE | START),
    *(post("start", START_PATH, name, "{}", type_) for name, type_ in CONTENT_TYPES.items()),
    post("start", START_PATH, "too_large", " " * (LIMIT - 1) + "{}"),
    *posts("send", SEND_PATH, ANY_ROUTE | SEND_SHAPES | FIELDS | VALUES | PAIRS),
    *(post("send", SEND_PATH, name, send(), type_) for name, type_ in CONTENT_TYPES.items()),
    post("send", SEND_PATH, "as_large_as_allowed", padded(LIMIT)),
    post("send", SEND_PATH, "too_large", padded(LIMIT + 1)),
    # The path is looked at before the body.
    *(
        post("send", f"/comp/chat/{segment}/message/stream", name, "{")
        for name, segment in PATHS.items()
    ),
    post("send", f"/comp/chat/{NOBODY}/message/stream", "session_unknown", send(content="a")),
    post("send", f"/comp/chat/{NOBODY}/message/stream", "session_unknown_and_content", send()),
    Http(
        "send_session_of_another",
        "POST",
        SEND_PATH,
        send(content="a"),
        user="somebody_else",
    ),
    Settle("refused"),
    Calls("no_calls", {"": 0}),
    Sql(
        "no_messages",
        "SELECT count(*) FROM engine.chat_messages WHERE session_id = '{session}'",
        want="0",
    ),
    Sql(
        "one_session",
        "SELECT count(*) FROM engine.chat_sessions WHERE user_id = '{user:malformed}'",
        want="1",
    ),
]
