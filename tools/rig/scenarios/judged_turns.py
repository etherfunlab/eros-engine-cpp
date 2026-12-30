# SPDX-License-Identifier: MIT
"""Turns the judge decides: a reply with her needs and the scene director's place, a kiss refused, a
gift accepted and what it leaves behind, silence, two questions about the product, a judge that is
down, and a picture from the user. Then two turns whose tone is `emotional`, by a chance of one and
for the action.

The judge names a cadence in every verdict, so no nudges are drawn. Each user has a session of
their own.
"""

import hashlib
import json

from answers import says
from steps import Calls, Http, Restart, Settle, Sql, Within

ZONE = "America/Chicago"  # Aria's clock, which the prompt's `[now]` line reads.

JUDGE, DIRECTOR, SECRETARY = "rig/judge", "rig/director", "rig/secretary"
PRODUCT, VISION = "rig/product", "rig/vision"

JUDGED = f"""
[tasks.pde_decision]
model = "{JUDGE}"
temperature = 0.3
max_tokens = 400
filter_prompt = "Decide how she meets the turn."
"""
SECTIONS = f"""{JUDGED}
[tasks.chat_product_qa]
model = "{PRODUCT}"
temperature = 0.3
max_tokens = 800
filter_prompt = "Answer from the product sheet."

[tasks.pde_scene]
model = "{DIRECTOR}"
filter_prompt = "Say where she is."

[tasks.scene_extraction]
model = "{SECRETARY}"
filter_prompt = "Note where she is now."

[tasks.chat_vision]
model = "{VISION}"
filter_prompt = "Describe the picture."
"""
EMOTIONAL = f"""{JUDGED}
[tasks.chat_companion.tones]
emotional = 1.0
"""

WALK = "河边今天风大吗"
KISS = "过来一下"
COFFEE = "给你带了杯拿铁"
AFTERWARDS = "咖啡还合口味吗"
SILENT = "嗯嗯随便吧"
ABOUT, AGAIN = "你们这个软件是谁做的", "那它要钱吗"
RULED = "今晚想早点睡"
CAT = "看这只猫"
CRAVING, THREAT = "今天有点想你", "你再这样我就不客气了"


def streamed(model: str, pieces: list[dict], containing: str) -> dict:
    """The provider's rule for one streamed call to `model` that holds `containing`: a frame for
    each of the deltas."""
    generation = f"fake-gen-{hashlib.sha256((model + containing).encode()).hexdigest()[:16]}"
    frames = [
        {"id": generation, "model": model, "choices": [{"delta": piece}]} for piece in pieces
    ]
    frames.append(
        {
            "id": generation,
            "model": model,
            "choices": [{"delta": {}, "finish_reason": "stop"}],
            "usage": {"prompt_tokens": 200, "completion_tokens": 30, "total_tokens": 230},
        }
    )
    chunks = [{"data": f"data: {json.dumps(frame, ensure_ascii=False)}\n\n"} for frame in frames]
    return {
        "match": {"model": model, "body_contains": containing},
        "respond": {"chunks": [*chunks, {"data": "data: [DONE]\n\n"}]},
    }


def verdict(message: str, **fields: object) -> dict:
    """The judge's answer to `message`, after a thought."""
    said = json.dumps({"action": "reply_text", "reply_mode": "follow"} | fields, ensure_ascii=False)
    thought = [{"reasoning": "先想想，"}, {"reasoning": "他在等我。"}]
    return streamed(JUDGE, [*thought, {"content": said[:20]}, {"content": said[20:]}], message)


def needs(social: str, emotional: str, outing: str | None, indulgence: str | None) -> dict:
    levels = {"social": social, "emotional": emotional, "outing": outing, "indulgence": indulgence}
    return {"needs": levels}


RULES = [
    verdict(
        WALK,
        inner_state="有点想出去走走",
        reason="他问起天气",
        clothing="米色风衣",
        **needs("high", "low", "high", None),
    ),
    says(DIRECTOR, {"now": "在河边的长椅上"}, WALK),
    says(SECRETARY, "沿着河岸往回走", WALK),
    verdict(KISS, inner_state="还不想这么亲近", action_response="refuse"),
    says(DIRECTOR, {"now": "在书店里理货"}, KISS),
    says(SECRETARY, "（无）", KISS),
    verdict(COFFEE, action_response="accept", **needs("mid", "mid", "mid", "high")),
    says(DIRECTOR, {"now": "在书店的柜台后面", "after": "端着咖啡靠在柜台边"}, COFFEE),
    says(SECRETARY, "在柜台后面喝咖啡", COFFEE),
    verdict(AFTERWARDS, inner_state="心情不错"),
    says(DIRECTOR, {"now": "[什么都没有]"}, AFTERWARDS),
    says(SECRETARY, "在柜台后面整理发票", AFTERWARDS),
    verdict(SILENT, action="ghost", inner_state="懒得理他", **needs("low", "mid", None, None)),
    verdict(ABOUT, action="product_qa"),
    streamed(PRODUCT, [{"content": "是一个"}, {"content": "小团队做的。"}], ABOUT),
    verdict(AGAIN, action="product_qa"),
    streamed(PRODUCT, [{"content": "可以免费用。"}], AGAIN),
    {
        "match": {"model": JUDGE, "body_contains": RULED},
        "respond": {
            "openrouter_error": {"status": 503, "code": 503, "message": "no provider available"}
        },
    },
    says(DIRECTOR, {"now": "在家里收拾"}, RULED),
    says(SECRETARY, "在卧室铺床", RULED),
    verdict(CAT, inner_state="被猫可爱到了"),
    says(
        VISION,
        {"description": "一只橘猫趴在书堆上", "ocr_text": "营业中", "people": None, "scene": "书店"},
    ),
    says(DIRECTOR, {"now": "在书店里逗猫"}, CAT),
    says(SECRETARY, "在书店里", CAT),
    verdict(CRAVING, **needs("high", "high", "mid", "mid")),
    verdict(THREAT, action_response="refuse"),
]


def start(user: str) -> Http:
    return Http(
        f"{user}_start",
        "POST",
        "/comp/chat/start",
        {"genome_id": "{genome}"},
        user=user,
        save={"session": "session_id", "instance": "instance_id"},
        status=200,
    )


def turn(user: str, number: int, message: str, frames: tuple[str, ...], until: tuple[str, ...],
         calls: dict[str, int], **options: object) -> list:
    """The turn `number` of the user's session."""
    name = f"{user}_{number}"
    return [
        Http(
            f"{name}_send",
            "POST",
            "/comp/chat/{session}/message/stream",
            {"content": message, "client_msg_id": f"rig-judged-{name:->16}", **options},
            user=user,
            status=200,
            frames=frames,
        ),
        Settle(
            f"{name}_settled",
            until=(
                f"SELECT count(*) = {number} FROM engine.chat_turn_queue "
                "WHERE session_id = '{session}' AND status = 'done'",
                f"SELECT count(*) = {number} FROM engine.companion_decision_events "
                "WHERE session_id = '{session}'",
                *until,
            ),
        ),
        Calls(f"{name}_calls", {f'"model":"{JUDGE}"': 1} | calls),
    ]


def replied(number: int, scenes: int = 2) -> tuple[str, ...]:
    """What is written by the end of the `number`th reply, and of `scenes` scene calls for each."""
    return (
        f"SELECT count(*) = {2 * number} FROM engine.companion_memories "
        "WHERE session_id = '{session}'",
        f"SELECT count(*) = {number} FROM engine.companion_affinity_events e "
        "JOIN engine.companion_affinity a ON a.id = e.affinity_id "
        "WHERE a.session_id = '{session}'",
        f"SELECT count(*) = {scenes * number} FROM engine.chat_scene_events "
        "WHERE session_id = '{session}'",
    )


def in_time(user: str) -> Within:
    return Within(f"{user}_in_time", since=f"{user}_start", seconds=60)


def decided(user: str, want: str) -> Sql:
    return Sql(
        f"{user}_decided",
        "SELECT string_agg(concat_ws(':', status, action, proposed_action), ' ' ORDER BY "
        "created_at) FROM engine.companion_decision_events WHERE session_id = '{session}'",
        want=want,
    )


WORDS = ("meta", "delta", "done", "final")
SCENES = {f'"model":"{DIRECTOR}"': 1, f'"model":"{SECRETARY}"': 1}

# Enough messages for her to be allowed a silence. They are of the run itself: the judge is told the
# hours since the last one.
EARLIER = """
INSERT INTO engine.chat_messages (session_id, role, content, sent_at)
SELECT '{session}', CASE n % 2 WHEN 0 THEN 'user' ELSE 'assistant' END, '第' || n || '句',
       now() + n * interval '1 microsecond'
FROM generate_series(1, 30) n
"""

STEPS = [
    Sql("genome", "SELECT id FROM engine.persona_genomes WHERE name = 'Aria'", save="genome"),
    Restart("judged", {}, SECTIONS),
    start("stroller"),
    *turn("stroller", 1, WALK, ("reasoning", "body_state", *WORDS), replied(1), SCENES,
          user_timezone=ZONE),
    in_time("stroller"),
    decided("stroller", "ok:reply_text:reply_text"),
    start("kisser"),
    *turn("kisser", 1, KISS, ("reasoning", "action_response", *WORDS), replied(1), SCENES,
          action={"type": "kiss"}),
    in_time("kisser"),
    start("giver"),
    *turn("giver", 1, COFFEE, ("reasoning", "action_response", "body_state", *WORDS), replied(1),
          SCENES, action={"type": "give", "item": "coffee"}),
    *turn("giver", 2, AFTERWARDS, ("reasoning", "body_state", *WORDS), replied(2), SCENES),
    in_time("giver"),
    start("bored"),
    Sql("bored_earlier", EARLIER),
    *turn("bored", 1, SILENT, ("reasoning", "body_state", "meta", "done", "final"), (),
          {f'"model":"{SECRETARY}"': 0}),
    decided("bored", "ok:ghost:ghost"),
    start("asker"),
    *turn("asker", 1, ABOUT, ("reasoning", *WORDS), (), {f'"model":"{PRODUCT}"': 1}),
    *turn("asker", 2, AGAIN, ("reasoning", *WORDS), (), {f'"model":"{PRODUCT}"': 1}),
    decided("asker", "ok:product_qa:product_qa ok:product_qa:product_qa"),
    start("sleeper"),
    *turn("sleeper", 1, RULED, WORDS, replied(1), SCENES),
    in_time("sleeper"),
    start("shower"),
    *turn("shower", 1, CAT, ("reasoning", *WORDS), replied(1), SCENES | {f'"model":"{VISION}"': 1},
          image_url="https://rig.invalid/cat.png"),
    in_time("shower"),
    Restart("emotional", {}, EMOTIONAL),
    start("craver"),
    *turn("craver", 1, CRAVING, ("reasoning", "body_state", *WORDS), replied(1, 0), {}),
    in_time("craver"),
    start("threatener"),
    *turn("threatener", 1, THREAT, ("reasoning", "action_response", *WORDS), replied(1, 0), {},
          action={"type": "threaten"}),
    in_time("threatener"),
    Sql(
        "tones",
        "SELECT string_agg(m.metadata->>'tone', ' ') FROM engine.chat_messages m "
        "JOIN engine.chat_sessions s ON s.id = m.session_id "
        "WHERE s.user_id IN ('{user:craver}', '{user:threatener}') AND m.role = 'assistant'",
        want="emotional emotional",
    ),
]
