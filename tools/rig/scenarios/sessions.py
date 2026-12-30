# SPDX-License-Identifier: MIT
"""The routes about a user's sessions: the bundled start, the image request of a stored turn, the
list of sessions, the two profiles, marking a session read and archiving a relationship.

Nothing here runs a turn. Each part has a user of its own.
"""

from steps import Calls, Http, Settle, Sql

ZONE = "UTC"


def uid(kind: str, number: int) -> str:
    """A fixed id: `kind` is four hex digits."""
    return f"00000000-0000-4000-{kind}-{number:012d}"


NOBODY = uid("8fff", 0)
BFF_START = "/bff/v1/comp/chat/start"


def start(
    user: str, name: str, path: str = "/comp/chat/start", status: int = 200, **body
) -> Http:
    """A start; one that works saves the ids the steps after it use."""
    return Http(
        name,
        "POST",
        path,
        body or {"genome_id": "{genome}"},
        user=user,
        save={"session": "session_id", "instance": "instance_id"} if status == 200 else {},
        status=status,
    )


def messages(first: int, count: int) -> str:
    """Rows of the session last started, a second apart."""
    rows = ", ".join(
        f"('{uid('8e00', first + n)}', '{{session}}', "
        f"'{'assistant' if n % 2 else 'user'}', 'row {n}', "
        f"'2026-12-01T10:{n // 60:02d}:{n % 60:02d}Z')"
        for n in range(count)
    )
    columns = "id, session_id, role, content, sent_at"
    return f"INSERT INTO engine.chat_messages ({columns}) VALUES {rows}"


BUNDLED = [
    start("bundled", "bundled_new", BFF_START),
    Sql("bundled_rows", messages(1, 55)),
    start("bundled", "bundled_resumed", BFF_START),
    *(
        start("bundled", f"bundled_{name}", BFF_START, genome_id="{genome}", history_limit=limit)
        for name, limit in {
            "none": 0,
            "negative": -(2**63),
            "three": 3,
            "many": 99,
            "null": None,
        }.items()
    ),
    *(
        start(
            "bundled",
            f"bundled_{name}",
            BFF_START,
            status=422,
            genome_id="{genome}",
            history_limit=limit,
        )
        for name, limit in {
            "too_big": 2**63,
            "too_small": -(2**63) - 1,
            "a_float": 3.0,
            "a_string": "3",
            "a_bool": True,
            "an_array": [3],
        }.items()
    ),
    start("bundled", "bundled_by_instance", BFF_START, instance_id="{instance}", history_limit=1),
    start("bundled", "bundled_voice", BFF_START, genome_id="{genome}", channel="voice"),
    start("bundled", "bundled_unknown", BFF_START, status=404, genome_id=NOBODY),
    start("bundled", "bundled_no_id", BFF_START, status=400, history_limit=1),
    start("bundled", "bundled_forced", BFF_START, genome_id="{genome}", force_new=True),
    Http("bundled_no_body", "POST", BFF_START, "", user="bundled"),
    Http("bundled_no_type", "POST", BFF_START, "{}", user="bundled", content_type=None),
    Http("bundled_array", "POST", BFF_START, "[]", user="bundled"),
    Http(
        "bundled_twice",
        "POST",
        BFF_START,
        '{"history_limit":1,"history_limit":2}',
        user="bundled",
    ),
]

EVENT, EVENT_WITHOUT_PROMPT, EVENT_OF_ANOTHER = (uid("8e10", number) for number in range(1, 4))
ANOTHER = uid("8e70", 1)  # A session of the same user.
# The metadata of a message, for each answer the image request can give.
IMAGES = {
    "whole": f'{{"image": {{"compose_event_id": "{EVENT}", "image_ref": "previous", '
    '"aspect_ratio": "3:4", "companion": {"instance_id": "{instance}", '
    '"member_session_id": "{session}"}}}',
    "bare": f'{{"image": {{"compose_event_id": "{EVENT}"}}}}',
    "wrong_types": f'{{"image": {{"compose_event_id": "{EVENT}", "image_ref": 1, '
    '"aspect_ratio": null, "companion": {"instance_id": "x"}}}',
    "no_metadata": None,
    "no_image": '{"action": {"type": "kiss"}}',
    "null_image": '{"image": null}',
    "no_event": '{"image": {"image_ref": "previous"}}',
    "bad_event": '{"image": {"compose_event_id": "x"}}',
    "unknown_event": f'{{"image": {{"compose_event_id": "{NOBODY}"}}}}',
    "no_prompt": f'{{"image": {{"compose_event_id": "{EVENT_WITHOUT_PROMPT}"}}}}',
    "event_of_another": f'{{"image": {{"compose_event_id": "{EVENT_OF_ANOTHER}"}}}}',
}
IMAGE_ROWS = ", ".join(
    f"('{uid('8e20', number)}', '{{session}}', 'assistant', 'x', '2026-12-01T10:00:00Z', "
    + ("NULL)" if metadata is None else f"'{metadata}')")
    for number, metadata in enumerate(IMAGES.values())
)


def image_request(message: str) -> str:
    return f"/comp/chat/{{session}}/messages/{message}/image-request"


IMAGE_REQUESTS = [
    start("images", "images_start"),
    Sql(
        "images_events",
        "INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) "
        f"VALUES ('{ANOTHER}', '{{user:images}}', '{{instance}}', 'voice');\n"
        "INSERT INTO engine.chat_images_events (id, source, user_id, instance_id, session_id, "
        "status, inputs, composed_prompt, attempts) VALUES "
        f"('{EVENT}', 'chat_reply_image', '{{user:images}}', '{{instance}}', '{{session}}', "
        "'ok', '{}', 'a cat, 一只猫 \"x\"', 1), "
        f"('{EVENT_WITHOUT_PROMPT}', 'chat_reply_image', '{{user:images}}', '{{instance}}', "
        "'{session}', 'exhausted', '{}', NULL, 3), "
        f"('{EVENT_OF_ANOTHER}', 'chat_reply_image', '{{user:images}}', NULL, '{ANOTHER}', "
        "'ok', '{}', 'another', 1)",
    ),
    Sql(
        "images_rows",
        "INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, metadata) "
        f"VALUES {IMAGE_ROWS}",
    ),
    *(
        Http(
            f"images_{name}",
            "GET",
            image_request(uid("8e20", number)),
            user="images",
            status=200 if name in ("whole", "bare", "wrong_types") else 404,
        )
        for number, name in enumerate(IMAGES)
    ),
    Http("images_no_message", "GET", image_request(NOBODY), user="images"),
    Http("images_another_user", "GET", image_request(uid("8e20", 0)), user="images_other"),
]

SESSIONS = "/comp/chat/{user:reader}/sessions"
PROFILE = "/comp/user/{user:reader}/profile"
CHARACTER = "/comp/instance/{instance}/profile"
READ = "/comp/chat/{session}/read"
READER = [
    Http("reader_no_sessions", "GET", SESSIONS, user="reader"),
    Http("reader_no_profile", "GET", PROFILE, user="reader"),
    start("reader", "reader_start"),
    Http("reader_no_character", "GET", CHARACTER, user="reader"),
    Sql(
        "reader_rows",
        "UPDATE engine.chat_sessions SET last_active_at = '2026-12-01T10:00:00Z' "
        "WHERE id = '{session}';\n"
        "INSERT INTO engine.chat_sessions "
        "(id, user_id, instance_id, channel, last_active_at, is_converted, archived) VALUES "
        f"('{uid('8e30', 1)}', '{{user:reader}}', '{{instance}}', 'voice', "
        "'2026-12-01T12:00:00.000001Z', true, false), "
        f"('{uid('8e30', 2)}', '{{user:reader}}', '{{instance}}', 'text', "
        "'2026-12-01T13:00:00Z', false, true), "
        f"('{uid('8e30', 3)}', '{{user:reader}}', '{{instance}}', 'activity', "
        "'2026-12-01T14:00:00Z', false, false), "
        f"('{uid('8e30', 4)}', '{{user:reader}}', NULL, 'group', "
        "'2026-12-01T11:00:00Z', false, false);\n"
        "INSERT INTO engine.human_insights (user_id, occupation, love_values, interests, kinks, "
        "education, updated_at) VALUES ('{user:reader}', 'baker', '真诚', "
        "ARRAY['tea', 'chess \"blitz\"'], ARRAY[]::text[], '', '2026-12-01T10:00:00.5Z');\n"
        "INSERT INTO engine.character_insights (instance_id, location, desires, likes, "
        "updated_at) VALUES ('{instance}', 'Oslo', 'rest', ARRAY['rain'], "
        "'2026-12-01T10:00:00Z');\n"
        "INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, read_at) "
        "VALUES "
        f"('{uid('8e40', 1)}', '{{session}}', 'user', 'a', '2026-12-01T10:00:00Z', NULL), "
        f"('{uid('8e40', 2)}', '{{session}}', 'assistant', 'b', '2026-12-01T10:00:01Z', NULL), "
        f"('{uid('8e40', 3)}', '{{session}}', 'assistant', 'c', '2026-12-01T10:00:02Z', "
        "'2026-12-01T10:00:03Z'), "
        f"('{uid('8e40', 4)}', '{{session}}', 'system_error', 'd', '2026-12-01T10:00:04Z', NULL)",
    ),
    Http("reader_sessions", "GET", SESSIONS, user="reader"),
    Http("reader_profile", "GET", PROFILE, user="reader"),
    Http("reader_character", "GET", CHARACTER, user="reader"),
    Http("reader_read", "POST", READ, user="reader", status=200),
    Http("reader_read_again", "POST", READ, user="reader"),
    Http("reader_read_history", "GET", "/comp/chat/{session}/history", user="reader"),
    Http("reader_read_archived", "POST", f"/comp/chat/{uid('8e30', 2)}/read", user="reader"),
    Http("reader_read_unknown", "POST", f"/comp/chat/{NOBODY}/read", user="reader"),
    Http("reader_character_unknown", "GET", f"/comp/instance/{NOBODY}/profile", user="reader"),
    Http("other_sessions", "GET", SESSIONS, user="reader_other"),
    Http("other_profile", "GET", PROFILE, user="reader_other"),
    Http("other_character", "GET", CHARACTER, user="reader_other"),
    Http("other_read", "POST", READ, user="reader_other"),
    Http("nobody_sessions", "GET", SESSIONS),
    Http("nobody_read", "POST", READ),
    # An instance that is no longer active has none.
    Sql(
        "reader_archive_instance",
        "UPDATE engine.persona_instances SET status = 'archived' WHERE id = '{instance}'",
    ),
    Http("reader_character_archived", "GET", CHARACTER, user="reader"),
]

# A row for the instance in every table the archive clears, a date under way and a group.
RELATIONSHIP = f"""
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('{uid("8e50", 1)}', '{{user:leaver}}', '{{instance}}', 'voice'),
  ('{uid("8e50", 2)}', '{{user:leaver}}', '{{instance}}', 'activity'),
  ('{uid("8e50", 3)}', '{{user:leaver}}', NULL, 'group');
INSERT INTO engine.chat_session_members (group_session_id, member_session_id)
VALUES ('{uid("8e50", 3)}', '{{session}}');
INSERT INTO engine.chat_messages (session_id, role, content, sent_at)
VALUES ('{{session}}', 'user', 'kept', '2026-12-01T10:00:00Z');
INSERT INTO engine.persona_events
  (id, instance_id, session_id, event_key, kind, started_at, ends_at) VALUES
  ('{uid("8e60", 1)}', '{{instance}}', '{{session}}', 'rig:1', 'on_a_date',
   '2026-12-01T10:00:00Z', '2126-12-01T10:00:00Z'),
  ('{uid("8e60", 2)}', '{{instance}}', '{{session}}', 'rig:2', 'on_a_date',
   '2125-12-01T10:00:00Z', '2126-12-01T10:00:00Z'),
  ('{uid("8e60", 3)}', '{{instance}}', '{{session}}', 'rig:3', 'traveling_together',
   '2026-12-01T10:00:00Z', '2126-12-01T10:00:00Z');
INSERT INTO engine.activities (session_id, sub_session_id, event_id, duration, place, content)
VALUES ('{{session}}', '{uid("8e50", 2)}', '{uid("8e60", 1)}', 'mid', 'park', 'walk');
INSERT INTO engine.companion_memories (session_id, user_id, instance_id, content, embedding)
SELECT '{{session}}', '{{user:leaver}}', i.id, 'm', array_fill(0.5::real, ARRAY[512])::vector
FROM (VALUES ('{{instance}}'::uuid), (NULL)) AS i(id);
INSERT INTO engine.companion_affinity (session_id, user_id, instance_id)
VALUES ('{{session}}', '{{user:leaver}}', '{{instance}}');
INSERT INTO engine.character_insights (instance_id) VALUES ('{{instance}}');
INSERT INTO engine.chat_scene_state (instance_id) VALUES ('{{instance}}');
INSERT INTO engine.user_insights (instance_id) VALUES ('{{instance}}');
INSERT INTO engine.relationship_scan_state (instance_id, scanned_through_at, live_from_at)
VALUES ('{{instance}}', now(), now());
INSERT INTO engine.relationship_episodes (instance_id, summary, started_at, ended_at)
VALUES ('{{instance}}', 'e', now(), now());
INSERT INTO engine.relationship_arcs (instance_id, opening, arc, folded_through)
VALUES ('{{instance}}', 'o', 'a', now());
INSERT INTO engine.relationship_journal
  (instance_id, occurred_on, kind, realm, summary, source, recurrence)
VALUES ('{{instance}}', '2026-12-01', 'moment', 'real', 's', 'llm', 'none');
INSERT INTO engine.persona_story_insights (instance_id, owner_uid, city, digest)
VALUES ('{{instance}}', '{{user:leaver}}', 'Cork', 'digest');
"""
ARCHIVE = "/comp/instance/{instance}/sessions"
LEAVER = [
    start("leaver", "leaver_start"),
    Sql("leaver_rows", RELATIONSHIP),
    Http("leaver_other", "DELETE", ARCHIVE, user="leaver_other"),
    Http("leaver_nobody", "DELETE", ARCHIVE),
    Http("leaver_unknown", "DELETE", f"/comp/instance/{NOBODY}/sessions", user="leaver"),
    Http("leaver_archive", "DELETE", ARCHIVE, user="leaver", status=200),
    Http("leaver_archive_again", "DELETE", ARCHIVE, user="leaver"),
    Http("leaver_sessions", "GET", "/comp/chat/{user:leaver}/sessions", user="leaver"),
    Http("leaver_history", "GET", "/comp/chat/{session}/history", user="leaver"),
    Http("leaver_character", "GET", CHARACTER, user="leaver"),
    start("leaver", "leaver_start_again"),
]

STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    *BUNDLED,
    *IMAGE_REQUESTS,
    *READER,
    *LEAVER,
    Settle("done"),
    Calls("no_calls", {"": 0}),
    Sql(
        "read_once",
        "SELECT count(*) FROM engine.chat_messages m "
        "JOIN engine.chat_sessions s ON s.id = m.session_id "
        "WHERE s.user_id = '{user:reader}' AND m.read_at IS NOT NULL",
        want="3",
    ),
    Sql(
        "one_session_left",
        "SELECT string_agg(channel, ',' ORDER BY channel) FROM engine.chat_sessions "
        "WHERE user_id = '{user:leaver}' AND NOT archived",
        want="group,text",
    ),
]
