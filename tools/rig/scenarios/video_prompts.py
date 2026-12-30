# SPDX-License-Identifier: MIT
"""The prompts of videos that set a picture of hers in motion: jobs read while they run and at
their end, with the picture and without, those whose models fail, one the engine left, and what the
two routes refuse."""

import json

from answers import fails, says
from steps import Calls, Http, Restart, Settle, Sql

ZONE = "UTC"
USER = "animator"
ONE, TWO = "rig/motion-one", "rig/motion-two"
SECTIONS = f"""
[tasks.chat_video_prompt_compose]
model = "{ONE}"
fallback = ["{TWO}"]
filter_prompt = "SAY WHAT MOVES"
temperature = 0.5
top_p = 0.8
max_tokens = 300
timeout_secs = 5
"""


def uid(number: int) -> str:
    return f"0f1d0000-0000-4000-8000-{number:012d}"


GENOME, MINE, SESSION, GROUP, AUDIT = (uid(number) for number in range(1, 6))
ASKED, PICTURE, BARE, WORDS, LEFT = (uid(number) for number in range(11, 16))
SEED = f"""
INSERT INTO engine.persona_genomes (id, name, system_prompt) VALUES
  ('{GENOME}', 'Nora', 'You are Nora.');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid) VALUES
  ('{MINE}', '{GENOME}', '{{user:{USER}}}');
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('{SESSION}', '{{user:{USER}}}', '{MINE}', 'text'),
  ('{GROUP}', '{{user:{USER}}}', NULL, 'group');
INSERT INTO engine.chat_images_events (id, source, user_id, instance_id, session_id, status, attempts,
                                       inputs, composed_prompt, created_at) VALUES
  ('{AUDIT}', 'chat_reply_image', '{{user:{USER}}}', '{MINE}', '{SESSION}', 'ok', 1,
   '{{"current_state": " 在坐火车 ", "intimacy": "她主导", "place": "车厢"}}', 'p',
   '2026-01-01T10:00:01Z');
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, metadata) VALUES
  ('{ASKED}', '{SESSION}', 'user', '拍张照', '2026-01-01T10:00:00Z', NULL),
  ('{PICTURE}', '{SESSION}', 'assistant', ' 看我 ', '2026-01-01T10:00:01Z',
   '{{"image": {{"prompt": " by the window ", "caption": " 风好大 ", "image_ref": "face",
      "compose_event_id": "{AUDIT}"}}}}'),
  ('{BARE}', '{SESSION}', 'assistant', '', '2026-01-01T10:00:02Z',
   '{{"image": {{"image_ref": "face"}}}}'),
  ('{WORDS}', '{SESSION}', 'assistant', 'words', '2026-01-01T10:00:03Z', NULL);
INSERT INTO engine.chat_video_events (id, message_id, status, inputs, created_at) VALUES
  ('{LEFT}', '{PICTURE}', 'pending', '{{}}', '2026-01-01T10:00:04Z');
"""


def about(content: str) -> str:
    """What only the calls of the job that asks for this hold."""
    return json.dumps(f"[对方想看到的]\n{content}", ensure_ascii=False)[1:-1]


def late(rule: dict, delay_ms: int) -> dict:
    return rule | {"respond": rule["respond"] | {"delay_ms": delay_ms}}


RULES = [
    late(says(ONE, {"prompt": " she turns to the camera "}, about("转身")), 2000),
    fails(ONE, 503, about("挥手")),
    says(TWO, " a slow wave ", about("挥手")),
    # Longer than a model is given to answer.
    late(says(ONE, "too late", about("眨眼")), 8000),
    says(TWO, {"prompt": "she blinks"}, about("眨眼")),
    fails(ONE, 500, about("跳舞")),
    fails(TWO, 529, about("跳舞"), retry_after="7"),
    says(ONE, " \n", about("唱歌")),
    says(TWO, {"prompt": " "}, about("唱歌")),
    says(ONE, "nothing moves", "（无）"),
]


def compose(name: str, body, status: int, session: str = SESSION, message: str = PICTURE,
            user: str | None = USER, **more) -> Http:
    path = f"/v2/comp/session/{session}/message/{message}/video/compose"
    return Http(name, "POST", path, body, user=user, status=status, **more)


def read(name: str, job: str, status: int, session: str = SESSION, message: str = PICTURE,
         user: str | None = USER, **more) -> Http:
    path = f"/v2/comp/session/{session}/message/{message}/video/compose/{job}"
    return Http(name, "GET", path, user=user, status=status, **more)


def told(name: str, want: str) -> Sql:
    """The state the last answer gave."""
    return Sql(f"{name}_told", "SELECT '{state}'", want=want)


def started(name: str, body: dict, message: str = PICTURE) -> list:
    return [
        compose(name, body, 202, message=message, save={"job": "job_id", "state": "status"}),
        told(name, "pending"),
    ]


def finished(name: str, calls: int, state: str, row: str, message: str = PICTURE) -> list:
    """The job has ended after this many calls: what its reader is told, and its row."""
    return [
        Settle(
            f"{name}_settled",
            until=("SELECT status <> 'pending' FROM engine.chat_video_events WHERE id = '{job}'",),
        ),
        Calls(f"{name}_calls", {"": calls}),
        read(f"{name}_read", "{job}", 200, message=message, save={"state": "status"}),
        told(f"{name}_read", state),
        Sql(
            f"{name}_row",
            "SELECT concat_ws(' ', status, attempts, last_failure, "
            "'upstream ' || coalesce(jsonb_array_length(llm_attempts), 0), "
            "'gateway ' || coalesce(jsonb_array_length(gateway_errors), 0), "
            "'generation ' || (generation_id IS NOT NULL)) "
            "FROM engine.chat_video_events WHERE id = '{job}'",
            want=row,
        ),
    ]


URL = "https://rig.invalid/nora.png"

STEPS = [
    Sql("seed", SEED),
    compose("not_configured", {}, 501),
    read("not_configured_read", LEFT, 501),
    Restart("configured", {}, SECTIONS),
    *started("turns", {"image_url": URL, "content": " 转身 "}),
    read("turns_running", "{job}", 200, save={"state": "status"}),
    told("turns_running", "pending"),
    *finished("turns", 1, "ok", "ok 1 upstream 0 gateway 0 generation true"),
    Sql(
        "url_kept_nowhere",
        "SELECT count(*) FROM engine.chat_video_events e WHERE e::text LIKE '%rig.invalid%'",
        want="0",
    ),
    *started("waves", {"content": "挥手"}),
    *finished("waves", 2, "ok", "ok 2 upstream 1 gateway 0 generation true"),
    *started("blinks", {"content": "眨眼"}),
    *finished("blinks", 2, "ok", "ok 2 upstream 0 gateway 1 generation true"),
    *started("dances", {"content": "跳舞"}),
    *finished(
        "dances", 2, "failed", "exhausted 2 upstream_error upstream 2 gateway 0 generation false"
    ),
    *started("sings", {"image_url": URL, "content": "唱歌"}),
    *finished(
        "sings", 2, "failed", "exhausted 2 empty_prompt upstream 0 gateway 0 generation true"
    ),
    # A picture nothing is known of.
    *started("bare", {}, BARE),
    *finished("bare", 1, "ok", "ok 1 upstream 0 gateway 0 generation true", BARE),
    read("left", LEFT, 200, save={"state": "status"}),
    told("left", "failed"),
    Sql(
        "left_row",
        f"SELECT status FROM engine.chat_video_events WHERE id = '{LEFT}'",
        want="pending",
    ),
    compose("not_mine", {}, 403, user="animator_other"),
    compose("nobody", {}, 401, user=None),
    compose("no_session", {}, 404, session=uid(77)),
    compose("in_a_group", {}, 409, session=GROUP),
    compose("no_message", {}, 404, message=uid(77)),
    compose("not_a_picture", {}, 409, message=WORDS),
    compose("bad_id", {}, 400, message="7"),
    compose("bad_url", {"image_url": "ftp://rig.invalid/a.png"}, 422),
    compose("too_long", {"content": "字" * 4097}, 422),
    compose("not_text", {"content": 7}, 422),
    compose("not_json", "{", 400),
    read("read_not_mine", LEFT, 403, user="animator_other"),
    read("read_nobody", LEFT, 401, user=None),
    read("read_no_job", uid(77), 404),
    read("read_of_another_picture", LEFT, 404, message=BARE),
    read("read_not_a_picture", LEFT, 409, message=WORDS),
    read("read_bad_id", "7", 400),
    Settle("refused"),
    Calls("no_calls", {"": 0}),
    Sql(
        "jobs",
        "SELECT count(*) FROM engine.chat_video_events e JOIN engine.chat_messages m "
        f"ON m.id = e.message_id WHERE m.session_id = '{SESSION}'",
        want="7",
    ),
]
