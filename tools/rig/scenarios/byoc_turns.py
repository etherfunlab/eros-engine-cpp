# SPDX-License-Identifier: MIT
"""Turns on a sealed (BYOC) character: the card comes with each request, and nothing of it is kept.

The cards below are `base64url(nonce ‖ ciphertext ‖ tag)` under AES-256-GCM with the nonce 1 to 12.
The key is 32 times the byte 7, for `OTHER_KEY` 32 times the byte 8. The document is
`{"spec":"eros-character","spec_version":"1","data":{"name":"Wren","system_prompt":"You keep a
lighthouse and speak in short, dry sentences. SEALED-PROMPT-MARK","art_metadata":{"gender":"female",
"timezone":"America/Chicago","possessions":["a brass telescope SEALED-ITEM-MARK"]}}}`, on one line;
`UNKNOWN_FIELD` has `"mark":1` after `art_metadata`.
"""

from steps import SECRETS, Calls, Http, Settle, Sql, Within

ZONE = "America/Chicago"  # The card's clock, which the prompt's `[now]` line reads.

USER, OTHER = "byoc_talker", "byoc_talker_other"
INSTANCE = "00000000-0000-4000-8d10-000000000001"
SESSION = "00000000-0000-4000-8d20-000000000001"

CARD = (
    "AQIDBAUGBwgJCgsMwF6b7g-JwBbHW3Bx5orAKLWXMFPGLkDFUoP_78k7GWhbfkcxaGnpb1uFarJYPSZSsRlYsZEK"
    "wXG5jcpu3JrxX5yasio_IggEGnBNSND8N8X26ntjvyKMfX78W-ctqbsCyNwINMBipO0lydlT8h3Ktrzh1zyd1idx"
    "06VeAtYnu-Rxn5OdLOHzVC86JLL8MSi9LWzvdWmZkzUXYv-e5H46KodRK8BJm_LdIMaRswYoms4RXCCl5pTgHUuw"
    "Cxd8jsYOCfwLK4oS_oC4eikKg3jYzL97MBqTmZ9KNhqB6nSZQTk1tcGFR7aOM3GnzPMy9F8H6J-4T-o8hrCGe3XM"
    "MHJzxKxUM10lcne13G9gZVh301mHF_nMe3RFDUpyINyWFmbX-cqERgVG"
)
OTHER_KEY = (
    "AQIDBAUGBwgJCgsMVlKW5duQ9aw0E75qO4EJKjxg9LKUcnwuRBxcpn7Woo8SwRvKXJ72uh2iNsHDZLUsA0P4VQbB"
    "ARcFdNG5AvBM6Lq833Bvn7aRpBlsYxPf0e_43Pwlid8h-6WnVveTiFxHGy_V2Xg_UzX6Mr-wiW-mMfFLTTQBin4s"
    "K21crwcC-UILcj3GIvT-5CRrsb_heGd_lv6L2NNOe-SWeBNHzq_mwU7KGNEcIoZWy5wbUY-UHD9kER3y5YAieJhB"
    "T-N8E-dNiCfonmmSI9ETLrHj9XoYm2LlJ4YRIuVatyJvC8hY0FL2l28qa9AfI2JLGfsVQqWg23LYKyHaXeoaEs0h"
    "brxSsx-BOifX2evcv0zVK0lul0Lc-Cfy6bkonNMMKP-3zpf18q7oY1Ot"
)
UNKNOWN_FIELD = (
    "AQIDBAUGBwgJCgsMwF6b7g-JwBbHW3Bx5orAKLWXMFPGLkDFUoP_78k7GWhbfkcxaGnpb1uFarJYPSZSsRlYsZEK"
    "wXG5jcpu3JrxX5yasio_IggEGnBNSND8N8X26ntjvyKMfX78W-ctqbsCyNwINMBipO0lydlT8h3Ktrzh1zyd1idx"
    "06VeAtYnu-Rxn5OdLOHzVC86JLL8MSi9LWzvdWmZkzUXYv-e5H46KodRK8BJm_LdIMaRswYoms4RXCCl5pTgHUuw"
    "Cxd8jsYOCfwLK4oS_oC4eikKg3jYzL97MBqTmZ9KNhqB6nSZQTk1tcGFR7aOM3GnzPMy9F8H6J-4T-o8hrCGe3XM"
    "MHJzxKxUM10lcne13G9gZVh301mHF_nMKisYH-MRYPH3FO3P0ZElar7kHvhn3C0mrLfk"
)

SEED = f"""
INSERT INTO engine.persona_instances (id, owner_uid, byoc_key)
VALUES ('{INSTANCE}', '{{user:{USER}}}', decode(repeat('07', 32), 'hex'));
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel)
VALUES ('{SESSION}', '{{user:{USER}}}', '{INSTANCE}', 'text')
"""


def send(
    name: str,
    status: int = 200,
    session: str = SESSION,
    user: str = USER,
    secret: str | None = SECRETS["BYOC_CALLER_SECRET"],
    client: str = "turn",
    **more,
) -> Http:
    """A message; `more` are the other fields of its body."""
    body = {"content": "灯塔今晚亮着吗？", "client_msg_id": f"rig-byoc-turns-{client:->13}"}
    return Http(
        name,
        "POST",
        f"/comp/chat/{session}/message/stream",
        body | more,
        user=user,
        headers={"x-byoc-caller-secret": secret} if secret else {},
        status=status,
        frames=("meta", "delta", "done", "final") if status == 200 else None,
    )


def tables_with(name: str, text: str) -> Sql:
    """Fails unless no row of the engine holds `text`."""
    query = "format('SELECT t::text AS t FROM engine.%I t', table_name)"
    return Sql(
        name,
        "SELECT coalesce(string_agg(table_name, ' '), 'none') FROM information_schema.tables "
        "WHERE table_schema = 'engine' AND table_type = 'BASE TABLE' "
        f"AND query_to_xml({query}, true, true, '')::text LIKE '%{text}%'",
        want="none",
    )


DATE = {"type": "date", "duration": "short", "place": "pier", "content": "walk"}
MESSAGES = f"SELECT count(*) FROM engine.chat_messages WHERE session_id = '{SESSION}'"

STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    Sql("seed", SEED),
    Http(
        "plain_start",
        "POST",
        "/comp/chat/start",
        {"genome_id": "{genome}"},
        user=USER,
        save={"plain": "session_id"},
        status=200,
    ),
    # What is refused leaves no row.
    send("no_card", 400),
    send("null_card", 400, character=None),
    send("empty_card", 400, character=""),
    send("not_base64", 400, character="!" + CARD[1:]),
    send("another_key", 403, character=OTHER_KEY),
    send("changed", 403, character=CARD[:-2] + "AA"),
    send("unknown_field", 400, character=UNKNOWN_FIELD),
    send("no_secret", 403, secret=None, character=CARD),
    send("wrong_secret", 403, secret="x", character=CARD),
    send("another_user", 403, user=OTHER, character=CARD),
    send("a_character_with_a_genome", 400, session="{plain}", character=CARD),
    send("a_date", 400, character=CARD, action=DATE),
    Sql("nothing_is_stored_yet", MESSAGES, want="0"),
    send("turn", character=CARD),
    Settle(
        "settled",
        until=(
            f"SELECT count(*) = 1 FROM engine.chat_turn_queue WHERE session_id = '{SESSION}' "
            "AND status = 'done'",
            f"SELECT count(*) = 2 FROM engine.companion_memories WHERE session_id = '{SESSION}'",
            "SELECT count(*) = 1 FROM engine.companion_affinity_events e "
            "JOIN engine.companion_affinity a ON a.id = e.affinity_id "
            f"WHERE a.session_id = '{SESSION}'",
        ),
    ),
    Within("in_time", since="turn", seconds=60),
    # The card is in the prompt of her reply.
    Calls("calls", {"SEALED-PROMPT-MARK": 1, "SEALED-ITEM-MARK": 1, '"stream":true': 1}),
    send("replay", character=CARD),
    send("replay_without_the_card", 400),
    Settle("replayed"),
    Calls("replay_calls", {"": 0}),
    Sql("one_turn", MESSAGES, want="2"),
    tables_with("no_row_holds_the_card", "SEALED-"),
    tables_with("no_row_holds_the_sealed_card", CARD[-40:].replace("_", "\\_")),
    Http("effects", "GET", f"/v2/comp/session/{SESSION}/effects", user=USER, status=200),
]
