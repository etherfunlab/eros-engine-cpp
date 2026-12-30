# SPDX-License-Identifier: MIT
"""The picture composer's own route: a prompt whole and as a stream, each way a call can end
without one, and what the route refuses."""

import json

from answers import fails, says, streams
from steps import SECRETS, Calls, Http, Restart, Settle, Sql

ZONE = "UTC"
USER = "painter"
ONE, TWO = "rig/compose-one", "rig/compose-two"
SECTIONS = f"""
[tasks.chat_image_prompt_compose]
model = "{ONE}"
fallback = ["{TWO}"]
filter_prompt = {{ soft = "COMPOSE SOFTLY", hard = "COMPOSE HARD" }}
temperature = 0.5
top_p = 0.8
max_tokens = 300
"""


def uid(number: int) -> str:
    return f"0a0f0000-0000-4000-8000-{number:012d}"


GENOME, MINE, THEIRS, SEALED = (uid(number) for number in range(1, 5))
SEED = f"""
INSERT INTO engine.persona_genomes (id, name, system_prompt, art_metadata)
VALUES ('{GENOME}', 'Nora', 'You are Nora.', '{{"appearance": " 银色短发 "}}');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid) VALUES
  ('{MINE}', '{GENOME}', '{{user:{USER}}}'),
  ('{THEIRS}', '{GENOME}', '{{user:painter_other}}');
INSERT INTO engine.persona_instances (id, owner_uid, byoc_key)
VALUES ('{SEALED}', '{{user:{USER}}}', decode(repeat('0f', 32), 'hex'));
"""


def about(content: str) -> str:
    """What only the call of the request with this content holds."""
    return json.dumps(f"[对方最新消息]\n{content}\n", ensure_ascii=False)[1:-1]


REPLY = {"prompt": " leaning on the rail, wind in her hair ", "caption": " 风好大 "}
PIECES = ['{"prompt": "by the ', "", 'window", "cap', 'tion": " "}']

RULES = [
    fails(ONE, 503, about("whole")),
    says(TWO, REPLY, about("whole")),
    says(ONE, "a plain subject", about("plain")),
    fails(ONE, 500, about("whole_down")),
    fails(TWO, 529, about("whole_down"), retry_after="7"),
    says(ONE, " ", about("whole_blank")),
    says(TWO, {"prompt": "", "caption": "c"}, about("whole_blank")),
    fails(ONE, 429, about("streamed")),
    streams(TWO, ["", *PIECES], about("streamed")),
    # The first model answered nothing, and was paid for all the same.
    streams(ONE, [""], about("abandoned")),
    streams(TWO, ["as ", "it is"], about("abandoned")),
    fails(ONE, 500, about("streamed_down")),
    fails(TWO, 429, about("streamed_down"), retry_after="11"),
    # Both name their generation before they break off.
    streams(ONE, [""], about("dies_early"), end="close"),
    streams(TWO, [""], about("dies_early"), end="close"),
    streams(ONE, ["half a "], about("dies_late"), end="close"),
    streams(ONE, [" ", "\n"], about("streamed_blank")),
    streams(ONE, ['{"prompt": " "}'], about("streamed_no_prompt")),
    # Longer than a model is given to answer.
    fails(ONE, 503, about("never_opens")),
    streams(TWO, ["late"], about("never_opens"), delay_ms=20000),
]


def compose(name: str, status: int, frames=None, instance: str = MINE, **fields) -> Http:
    """A request whose content is its own name, unless `fields` has another."""
    body = {"content": name, "stream": frames is not None} | fields
    path = f"/persona/{instance}/image/compose"
    return Http(name, "POST", path, body, user=USER, status=status, frames=frames)


def sent(name: str, body, status: int, instance: str = MINE, user=USER, **more) -> Http:
    path = f"/persona/{instance}/image/compose"
    return Http(name, "POST", path, body, user=user, status=status, **more)


def settled(name: str, calls: int, row: str) -> list:
    """The call has made this many provider calls and left this row."""
    return [
        Settle(f"{name}_settled"),
        Calls(f"{name}_calls", {"": calls}),
        Sql(
            f"{name}_row",
            "SELECT concat_ws(' ', source, status, attempts, last_failure, "
            "'generation ' || (generation_id IS NOT NULL)) FROM engine.chat_images_events "
            f"WHERE inputs->>'latest_user_msg' = '{name}'",
            want=row,
        ),
    ]


WHOLE, STREAM = "compose_endpoint", "compose_endpoint_stream"
TOLD = ("delta", "done")
BROKEN = ("delta", "error")
CARD = {"x-byoc-caller-secret": SECRETS["BYOC_CALLER_SECRET"]}

STEPS = [
    Sql("seed", SEED),
    compose("not_configured", 501),
    Restart("configured", {"BYOC_CALLER_SECRET": SECRETS["BYOC_CALLER_SECRET"]}, SECTIONS),
    compose(
        "whole", 200, scene=" 天台 ", style="anime", aspect_ratio="3:4", prompt_variant=" soft "
    ),
    *settled("whole", 2, f"{WHOLE} ok 2 generation true"),
    compose("plain", 200, prompt_variant="unheard_of"),
    *settled("plain", 1, f"{WHOLE} ok 1 generation true"),
    compose("whole_down", 529),
    *settled("whole_down", 2, f"{WHOLE} exhausted 2 upstream_error generation false"),
    compose("whole_blank", 502),
    *settled("whole_blank", 2, f"{WHOLE} exhausted 2 empty_prompt generation true"),
    compose("streamed", 200, TOLD, style="semi_realistic", prompt_variant="hard"),
    *settled("streamed", 2, f"{STREAM} ok 2 generation true"),
    compose("abandoned", 200, TOLD),
    *settled("abandoned", 2, f"{STREAM} ok 2 generation true"),
    # Until a model has given text the answer is not a stream, and an error has its status.
    compose("streamed_down", 429, stream=True),
    *settled("streamed_down", 2, f"{STREAM} exhausted 2 upstream_error generation false"),
    compose("dies_early", 502, stream=True),
    *settled("dies_early", 2, f"{STREAM} exhausted 2 gateway_error generation true"),
    compose("dies_late", 200, BROKEN),
    *settled("dies_late", 1, f"{STREAM} exhausted 1 gateway_error generation true"),
    compose("streamed_blank", 200, BROKEN),
    *settled("streamed_blank", 1, f"{STREAM} exhausted 1 empty generation true"),
    compose("streamed_no_prompt", 200, BROKEN),
    *settled("streamed_no_prompt", 1, f"{STREAM} exhausted 1 empty_prompt generation true"),
    compose("never_opens", 504, stream=True),
    *settled("never_opens", 2, f"{STREAM} exhausted 2 upstream_error generation false"),
    Sql(
        "generations",
        f"SELECT count(*) FROM engine.llm_generations WHERE model IN ('{ONE}', '{TWO}')",
        want="12",
    ),
    compose("blank", 422, content=" \n\u3000"),
    compose("content_too_long", 422, content="字" * 4097),
    compose("scene_too_long", 422, scene="景" * 8193),
    compose("bad_ratio", 422, aspect_ratio="2:1"),
    compose("bad_style", 422, style="oil"),
    compose("no_instance", 404, instance=uid(77)),
    compose("not_mine", 403, instance=THEIRS),
    compose("bad_instance", 400, instance="7"),
    compose("card_missing", 400, instance=SEALED),
    compose("card_unadmitted", 403, instance=SEALED, character="x"),
    sent("card_unadmitted_and_blank", {"content": "", "character": "x"}, 403, SEALED),
    sent("card_not_mine", {"content": "a", "character": "x"}, 403, THEIRS, headers=CARD),
    sent("card_for_a_genome", {"content": "a", "character": "x"}, 400, headers=CARD),
    sent("card_unreadable", {"content": "a", "character": "x"}, 400, SEALED, headers=CARD),
    sent(
        "card_of_another_key",
        {"content": "a", "character": "A" * 64},
        403,
        SEALED,
        headers=CARD,
    ),
    sent("no_content", {}, 422),
    sent("null_stream", {"content": "a", "stream": None}, 422),
    sent("not_json", "{", 400),
    sent("not_typed", {"content": "a"}, 415, content_type="text/plain"),
    sent("nobody", {"content": "a"}, 401, user=None),
    Settle("refused"),
    Calls("no_calls", {"": 0}),
]
